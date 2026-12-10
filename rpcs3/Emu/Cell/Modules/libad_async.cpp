#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(libad_async);

error_code sceAdAsyncOpenContext()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncConnectContext()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncSpaceOpen()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncFlushReports()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncSpaceClose()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncCloseContext()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncCacheSpaces()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncCacheSpacesCancel()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code sceAdAsyncFlushReportsCancel()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code libad_async_42FDBDFB()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

error_code libad_async_889864B4()
{
	UNIMPLEMENTED_FUNC(libad_async);
	return CELL_OK;
}

DECLARE(ppu_module_manager::libad_async)("libad_async", []()
{
	REG_FUNC(libad_async, sceAdAsyncOpenContext);
	REG_FUNC(libad_async, sceAdAsyncConnectContext);
	REG_FUNC(libad_async, sceAdAsyncSpaceOpen);
	REG_FUNC(libad_async, sceAdAsyncFlushReports);
	REG_FUNC(libad_async, sceAdAsyncSpaceClose);
	REG_FUNC(libad_async, sceAdAsyncCloseContext);
	REG_FUNC(libad_async, sceAdAsyncCacheSpaces);
	REG_FUNC(libad_async, sceAdAsyncCacheSpacesCancel);
	REG_FUNC(libad_async, sceAdAsyncFlushReportsCancel);
	REG_FNID(libad_async, 0x42FDBDFB, libad_async_42FDBDFB);
	REG_FNID(libad_async, 0x889864B4, libad_async_889864B4);
});
