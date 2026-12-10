#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellM2AACenc);

error_code naacEncClear()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncCreateInstance()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncEncode()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncFlush()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncGetAdifHeader()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncGetBufferRequest()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncGetDelay()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncGetLibraryVersion()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncGetPce()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncInit()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncQueryMemorySize()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncReleaseInstance()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code naacEncSetPCE()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

error_code cellM2AACenc_49C2841B()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellM2AACenc)("cellM2AACenc", []()
{
	REG_FUNC(cellM2AACenc, naacEncClear);
	REG_FUNC(cellM2AACenc, naacEncCreateInstance);
	REG_FUNC(cellM2AACenc, naacEncEncode);
	REG_FUNC(cellM2AACenc, naacEncFlush);
	REG_FUNC(cellM2AACenc, naacEncGetAdifHeader);
	REG_FUNC(cellM2AACenc, naacEncGetBufferRequest);
	REG_FUNC(cellM2AACenc, naacEncGetDelay);
	REG_FUNC(cellM2AACenc, naacEncGetLibraryVersion);
	REG_FUNC(cellM2AACenc, naacEncGetPce);
	REG_FUNC(cellM2AACenc, naacEncInit);
	REG_FUNC(cellM2AACenc, naacEncQueryMemorySize);
	REG_FUNC(cellM2AACenc, naacEncReleaseInstance);
	REG_FUNC(cellM2AACenc, naacEncSetPCE);
	REG_FNID(cellM2AACenc, 0x49C2841B, cellM2AACenc_49C2841B);
});
