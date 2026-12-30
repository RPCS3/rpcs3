#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellPhotoUtility2);

error_code cellPhotoUtility2_025C3010()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

error_code cellPhotoUtility2_1CD854D6()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

error_code cellPhotoUtility2_4107CEAF()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

error_code cellPhotoUtility2_47A255F8()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

error_code cellPhotoUtility2_7A6ACCA3()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

error_code cellPhotoUtility2_AC77650F()
{
	UNIMPLEMENTED_FUNC(cellPhotoUtility2);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellPhotoUtility2)("cellPhotoUtility2", []()
{
	REG_FNID(cellPhotoUtility2, 0x025C3010, cellPhotoUtility2_025C3010);
	REG_FNID(cellPhotoUtility2, 0x1CD854D6, cellPhotoUtility2_1CD854D6);
	REG_FNID(cellPhotoUtility2, 0x4107CEAF, cellPhotoUtility2_4107CEAF);
	REG_FNID(cellPhotoUtility2, 0x47A255F8, cellPhotoUtility2_47A255F8);
	REG_FNID(cellPhotoUtility2, 0x7A6ACCA3, cellPhotoUtility2_7A6ACCA3);
	REG_FNID(cellPhotoUtility2, 0xAC77650F, cellPhotoUtility2_AC77650F);
});
