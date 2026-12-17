#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellSailAvi);

void cellSailAviInitializeFuncTable(vm::ptr<u32> table)
{
	cellSailAvi.todo("cellSailAviInitializeFuncTable(table=*0x%x)", table);
}

DECLARE(ppu_module_manager::cellSailAvi)("cellSailAvi", []()
{
	REG_FUNC(cellSailAvi, cellSailAviInitializeFuncTable);
});
