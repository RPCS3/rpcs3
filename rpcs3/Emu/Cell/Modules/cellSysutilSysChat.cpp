#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellSysutilSysChat);

error_code cellSysutilSysChat_2DF103C5()
{
	UNIMPLEMENTED_FUNC(cellSysutilSysChat);
	return CELL_OK;
}

error_code cellSysutilSysChat_3FB4ECE2()
{
	UNIMPLEMENTED_FUNC(cellSysutilSysChat);
	return CELL_OK;
}

error_code cellSysutilSysChat_95F24E90()
{
	UNIMPLEMENTED_FUNC(cellSysutilSysChat);
	return CELL_OK;
}

error_code cellSysutilSysChat_A7DBA279()
{
	UNIMPLEMENTED_FUNC(cellSysutilSysChat);
	return CELL_OK;
}

error_code cellSysutilSysChat_D0E85432()
{
	UNIMPLEMENTED_FUNC(cellSysutilSysChat);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellSysutilSysChat)("cellSysutilSysChat", []()
{
	REG_FNID(cellSysutilSysChat, 0x2DF103C5, cellSysutilSysChat_2DF103C5);
	REG_FNID(cellSysutilSysChat, 0x3FB4ECE2, cellSysutilSysChat_3FB4ECE2);
	REG_FNID(cellSysutilSysChat, 0x95F24E90, cellSysutilSysChat_95F24E90);
	REG_FNID(cellSysutilSysChat, 0xA7DBA279, cellSysutilSysChat_A7DBA279);
	REG_FNID(cellSysutilSysChat, 0xD0E85432, cellSysutilSysChat_D0E85432);
});
