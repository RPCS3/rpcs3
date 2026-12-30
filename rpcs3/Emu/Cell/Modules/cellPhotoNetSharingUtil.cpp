#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellPhotoNetSharingUtil);

error_code cellPhotoNetSharingUtil_7173C1E4()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_A8895AF5()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_B27CB9C5()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_B3FBD3DF()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_BA754398()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_D2FDB4C5()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

error_code cellPhotoNetSharingUtil_E3CE14E9()
{
	UNIMPLEMENTED_FUNC(cellPhotoNetSharingUtil);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellPhotoNetSharingUtil)("cellPhotoNetSharingUtil", []()
{
	REG_FNID(cellPhotoNetSharingUtil, 0x7173C1E4, cellPhotoNetSharingUtil_7173C1E4);
	REG_FNID(cellPhotoNetSharingUtil, 0xA8895AF5, cellPhotoNetSharingUtil_A8895AF5);
	REG_FNID(cellPhotoNetSharingUtil, 0xB27CB9C5, cellPhotoNetSharingUtil_B27CB9C5);
	REG_FNID(cellPhotoNetSharingUtil, 0xB3FBD3DF, cellPhotoNetSharingUtil_B3FBD3DF);
	REG_FNID(cellPhotoNetSharingUtil, 0xBA754398, cellPhotoNetSharingUtil_BA754398);
	REG_FNID(cellPhotoNetSharingUtil, 0xD2FDB4C5, cellPhotoNetSharingUtil_D2FDB4C5);
	REG_FNID(cellPhotoNetSharingUtil, 0xE3CE14E9, cellPhotoNetSharingUtil_E3CE14E9);
});
