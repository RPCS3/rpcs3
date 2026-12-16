#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(libad_core);

error_code sceAdOpenContext()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdFlushReports()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdGetAssetInfo()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdCloseContext()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdGetSpaceInfo()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdGetConnectionInfo()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdConnectContext()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdCacheSpaces()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdCacheSpacesCancel()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdCacheSpacesPrepare()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdFlushReportsCancel()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdFlushReportsPrepare()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdGetConnectionMetadata()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdGetSpaceMetadata()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code sceAdWriteEventReport()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_260DB83D()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_29ACBC2F()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_4FE614D8()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_6AE5A677()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_78C41FF4()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_803CE9D2()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_9104F4BE()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_9374311F()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_A642E894()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_B00B4A26()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_D0B097E3()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_D9D902B4()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

error_code libad_core_E2985E22()
{
	UNIMPLEMENTED_FUNC(libad_core);
	return CELL_OK;
}

DECLARE(ppu_module_manager::libad_core)("libad_core", []()
{
	REG_FUNC(libad_core, sceAdOpenContext);
	REG_FUNC(libad_core, sceAdFlushReports);
	REG_FUNC(libad_core, sceAdGetAssetInfo);
	REG_FUNC(libad_core, sceAdCloseContext);
	REG_FUNC(libad_core, sceAdGetSpaceInfo);
	REG_FUNC(libad_core, sceAdGetConnectionInfo);
	REG_FUNC(libad_core, sceAdConnectContext);
	REG_FUNC(libad_core, sceAdCacheSpaces);
	REG_FUNC(libad_core, sceAdCacheSpacesCancel);
	REG_FUNC(libad_core, sceAdCacheSpacesPrepare);
	REG_FUNC(libad_core, sceAdFlushReportsCancel);
	REG_FUNC(libad_core, sceAdFlushReportsPrepare);
	REG_FUNC(libad_core, sceAdGetConnectionMetadata);
	REG_FUNC(libad_core, sceAdGetSpaceMetadata);
	REG_FUNC(libad_core, sceAdWriteEventReport);
	REG_FNID(libad_core, 0x260DB83D, libad_core_260DB83D);
	REG_FNID(libad_core, 0x29ACBC2F, libad_core_29ACBC2F);
	REG_FNID(libad_core, 0x4FE614D8, libad_core_4FE614D8);
	REG_FNID(libad_core, 0x6AE5A677, libad_core_6AE5A677);
	REG_FNID(libad_core, 0x78C41FF4, libad_core_78C41FF4);
	REG_FNID(libad_core, 0x803CE9D2, libad_core_803CE9D2);
	REG_FNID(libad_core, 0x9104F4BE, libad_core_9104F4BE);
	REG_FNID(libad_core, 0x9374311F, libad_core_9374311F);
	REG_FNID(libad_core, 0xA642E894, libad_core_A642E894);
	REG_FNID(libad_core, 0xB00B4A26, libad_core_B00B4A26);
	REG_FNID(libad_core, 0xD0B097E3, libad_core_D0B097E3);
	REG_FNID(libad_core, 0xD9D902B4, libad_core_D9D902B4);
	REG_FNID(libad_core, 0xE2985E22, libad_core_E2985E22);
});
