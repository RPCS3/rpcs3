#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellAvcEnc);

error_code cellAvcEncCancelAuInfo()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncCancelFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncCancelLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncCancelStream()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncClose()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncEncodeFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetAuInfo()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetFrameForInput()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetResult()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetStream()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncGetVersion()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncOpen()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncOpenEx()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncOpenExt()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncQueryPresetParameter()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncQueryResource()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncReleaseLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncReopen()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncRestart()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncSendEncCommand()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEncSetEndPoint()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_00ACD051()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_271914A7()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_45819DB2()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_4C3321AD()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_631DA12D()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_642217C3()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_A145FD82()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_A40EFEA0()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_B07DC83F()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_C70852E1()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_EC6AE3E8()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_F2C54F19()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

error_code cellAvcEnc_F35F477C()
{
	UNIMPLEMENTED_FUNC(cellAvcEnc);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellAvcEnc)("cellAvcEnc", []()
{
	REG_FUNC(cellAvcEnc, cellAvcEncCancelAuInfo);
	REG_FUNC(cellAvcEnc, cellAvcEncCancelFrame);
	REG_FUNC(cellAvcEnc, cellAvcEncCancelLocalDecodedFrame);
	REG_FUNC(cellAvcEnc, cellAvcEncCancelStream);
	REG_FUNC(cellAvcEnc, cellAvcEncClose);
	REG_FUNC(cellAvcEnc, cellAvcEncEncodeFrame);
	REG_FUNC(cellAvcEnc, cellAvcEncGetAuInfo);
	REG_FUNC(cellAvcEnc, cellAvcEncGetFrameForInput);
	REG_FUNC(cellAvcEnc, cellAvcEncGetLocalDecodedFrame);
	REG_FUNC(cellAvcEnc, cellAvcEncGetResult);
	REG_FUNC(cellAvcEnc, cellAvcEncGetStream);
	REG_FUNC(cellAvcEnc, cellAvcEncGetVersion);
	REG_FUNC(cellAvcEnc, cellAvcEncOpen);
	REG_FUNC(cellAvcEnc, cellAvcEncOpenEx);
	REG_FUNC(cellAvcEnc, cellAvcEncOpenExt);
	REG_FUNC(cellAvcEnc, cellAvcEncQueryPresetParameter);
	REG_FUNC(cellAvcEnc, cellAvcEncQueryResource);
	REG_FUNC(cellAvcEnc, cellAvcEncReleaseLocalDecodedFrame);
	REG_FUNC(cellAvcEnc, cellAvcEncReopen);
	REG_FUNC(cellAvcEnc, cellAvcEncRestart);
	REG_FUNC(cellAvcEnc, cellAvcEncSendEncCommand);
	REG_FUNC(cellAvcEnc, cellAvcEncSetEndPoint);
	REG_FNID(cellAvcEnc, 0x00ACD051, cellAvcEnc_00ACD051);
	REG_FNID(cellAvcEnc, 0x271914A7, cellAvcEnc_271914A7);
	REG_FNID(cellAvcEnc, 0x45819DB2, cellAvcEnc_45819DB2);
	REG_FNID(cellAvcEnc, 0x4C3321AD, cellAvcEnc_4C3321AD);
	REG_FNID(cellAvcEnc, 0x631DA12D, cellAvcEnc_631DA12D);
	REG_FNID(cellAvcEnc, 0x642217C3, cellAvcEnc_642217C3);
	REG_FNID(cellAvcEnc, 0xA145FD82, cellAvcEnc_A145FD82);
	REG_FNID(cellAvcEnc, 0xA40EFEA0, cellAvcEnc_A40EFEA0);
	REG_FNID(cellAvcEnc, 0xB07DC83F, cellAvcEnc_B07DC83F);
	REG_FNID(cellAvcEnc, 0xC70852E1, cellAvcEnc_C70852E1);
	REG_FNID(cellAvcEnc, 0xEC6AE3E8, cellAvcEnc_EC6AE3E8);
	REG_FNID(cellAvcEnc, 0xF2C54F19, cellAvcEnc_F2C54F19);
	REG_FNID(cellAvcEnc, 0xF35F477C, cellAvcEnc_F35F477C);
});
