#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellM4hdEnc);

error_code cellM4hdEncClose()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncEncodeFrame()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncGetAuInfo()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncGetResult()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncGetStream2()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncOpenEx()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncOpenEx2()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEncQueryResource()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

error_code cellM4hdEnc_0C06029F()
{
	UNIMPLEMENTED_FUNC(cellM4hdEnc);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellM4hdEnc)("cellM4hdEnc", []()
{
	REG_FUNC(cellM4hdEnc, cellM4hdEncClose);
	REG_FUNC(cellM4hdEnc, cellM4hdEncEncodeFrame);
	REG_FUNC(cellM4hdEnc, cellM4hdEncGetAuInfo);
	REG_FUNC(cellM4hdEnc, cellM4hdEncGetResult);
	REG_FUNC(cellM4hdEnc, cellM4hdEncGetStream2);
	REG_FUNC(cellM4hdEnc, cellM4hdEncOpenEx);
	REG_FUNC(cellM4hdEnc, cellM4hdEncOpenEx2);
	REG_FUNC(cellM4hdEnc, cellM4hdEncQueryResource);
	REG_FNID(cellM4hdEnc, 0x0C06029F, cellM4hdEnc_0C06029F);
});
