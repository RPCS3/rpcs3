#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellDtcpIpUtility);

error_code cellDtcpIpRead()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpFinalize()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpActivate()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpOpen()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpCheckActivation()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpInitialize()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpGetDecryptedData()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpStopSequence()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpSeek()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpStartSequence()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpSetEncryptedData()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpClose()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpSuspendActivationForDebug()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpCloseContent()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpFinalizeAuthentication()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpGetHttpStatusCode()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpInitializeAuthentication()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpInitializeEx()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpOpenContentEx()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpSetByteSeekRange()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpStartAuthentication()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpStopAuthentication()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpOpenEx()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpSetEncryptedDataEx()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpMoveClose()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpMoveCommitment()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpMoveOpen()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpMoveOpenEx()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

error_code cellDtcpIpMoveRead()
{
	UNIMPLEMENTED_FUNC(cellDtcpIpUtility);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellDtcpIpUtility)("cellDtcpIpUtility", []()
{
	static ppu_static_module cellDtcpIpUtilityClearTextByte("cellDtcpIpUtilityClearTextByte", []()
	{
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpCloseContent);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpFinalizeAuthentication);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpGetHttpStatusCode);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpInitializeAuthentication);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpInitializeEx);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpOpenContentEx);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpSetByteSeekRange);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpStartAuthentication);
		REG_FUNC(cellDtcpIpUtilityClearTextByte, cellDtcpIpStopAuthentication);
	});

	static ppu_static_module cellDtcpIpUtilityEx("cellDtcpIpUtilityEx", []()
	{
		REG_FUNC(cellDtcpIpUtilityEx, cellDtcpIpOpenEx);
		REG_FUNC(cellDtcpIpUtilityEx, cellDtcpIpSetEncryptedDataEx);
	});

	static ppu_static_module cellDtcpIpUtilityMove("cellDtcpIpUtilityMove", []()
	{
		REG_FUNC(cellDtcpIpUtilityMove, cellDtcpIpMoveClose);
		REG_FUNC(cellDtcpIpUtilityMove, cellDtcpIpMoveCommitment);
		REG_FUNC(cellDtcpIpUtilityMove, cellDtcpIpMoveOpen);
		REG_FUNC(cellDtcpIpUtilityMove, cellDtcpIpMoveOpenEx);
		REG_FUNC(cellDtcpIpUtilityMove, cellDtcpIpMoveRead);
	});

	REG_FUNC(cellDtcpIpUtility, cellDtcpIpRead);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpFinalize);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpActivate);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpOpen);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpCheckActivation);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpInitialize);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpGetDecryptedData);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpStopSequence);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpSeek);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpStartSequence);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpSetEncryptedData);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpClose);
	REG_FUNC(cellDtcpIpUtility, cellDtcpIpSuspendActivationForDebug);
});
