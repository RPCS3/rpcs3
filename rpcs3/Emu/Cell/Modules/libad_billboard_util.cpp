#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(libad_billboard_util);

error_code libad_billboard_util_47BC7BED()
{
	UNIMPLEMENTED_FUNC(libad_billboard_util);
	return CELL_OK;
}

DECLARE(ppu_module_manager::libad_billboard_util)("libad_billboard_util", []()
{
	REG_FNID(libad_billboard_util, 0x47BC7BED, libad_billboard_util_47BC7BED);
});
