#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellDecPsnvideoUtility);

error_code cellDecPsnvideoAllocProfiler()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoCloseTrack()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoDecryptSample()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoEvaluateLicense()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoFinalize()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoFreeProfiler()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoGetLicenseInfo()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoGetSignalControlInfo()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoInitialize()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellDecPsnvideoOpenTrack()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDLCheckActivationStatus()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDLExecActivation()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDLFin()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDLInit()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDLLicenseDownloadAndSave()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMActionCheck()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMActionDescribe()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMActionPerform()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMDecryptWithOffset()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMDeleteLicense()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMFin()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMFinSession()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMFinTrack()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMInit()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMInitSession()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMInitTrack()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMSetLicense()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMcencGetCID()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinDRMcencParsePsshBox()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinUtilityFinalize()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

error_code cellMarlinUtilityInitialize()
{
	UNIMPLEMENTED_FUNC(cellDecPsnvideoUtility);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellDecPsnvideoUtility)("cellDecPsnvideoUtility", []()
{
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoAllocProfiler);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoCloseTrack);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoDecryptSample);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoEvaluateLicense);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoFinalize);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoFreeProfiler);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoGetLicenseInfo);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoGetSignalControlInfo);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoInitialize);
	REG_FUNC(cellDecPsnvideoUtility, cellDecPsnvideoOpenTrack);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDLCheckActivationStatus);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDLExecActivation);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDLFin);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDLInit);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDLLicenseDownloadAndSave);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMActionCheck);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMActionDescribe);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMActionPerform);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMDecryptWithOffset);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMDeleteLicense);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMFin);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMFinSession);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMFinTrack);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMInit);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMInitSession);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMInitTrack);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMSetLicense);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMcencGetCID);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinDRMcencParsePsshBox);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinUtilityFinalize);
	REG_FUNC(cellDecPsnvideoUtility, cellMarlinUtilityInitialize);
});
