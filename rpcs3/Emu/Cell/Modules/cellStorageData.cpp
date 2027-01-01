#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellStorageData);

error_code cellStorageDataExportDirectory()
{
	UNIMPLEMENTED_FUNC(cellStorageData);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellStorageData)("cellStorageData", []()
{
	REG_FUNC(cellStorageData, cellStorageDataExportDirectory);
});
