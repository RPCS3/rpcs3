#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellM4vEnc);

error_code cellM4vEncCancelAuInfo()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncCancelFrame()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncCancelLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncCancelStream()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncClose()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncEncodeFrame()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetAuInfo()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetFrameForInput()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetResult()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetResult2()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetStream()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncGetVersion()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncOpen()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncOpenEx()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncOpenExt()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncQueryPresetParameter()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncQueryResource()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncReleaseLocalDecodedFrame()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncReopen()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncSendEncCommand()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncSetEndPoint()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEncTermIntercommuner()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_092B332D()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_0B195433()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_0EC868E9()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_507E60D8()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_7B7E9B4B()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_92BF1831()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_95D2B8F2()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_A329CDA3()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_A3EDEAC9()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_AB3B08B2()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_CCFEC845()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

error_code cellM4vEnc_FFFC12F5()
{
	UNIMPLEMENTED_FUNC(cellM4vEnc);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellM4vEnc)("cellM4vEnc", []()
{
	REG_FUNC(cellM4vEnc, cellM4vEncCancelAuInfo);
	REG_FUNC(cellM4vEnc, cellM4vEncCancelFrame);
	REG_FUNC(cellM4vEnc, cellM4vEncCancelLocalDecodedFrame);
	REG_FUNC(cellM4vEnc, cellM4vEncCancelStream);
	REG_FUNC(cellM4vEnc, cellM4vEncClose);
	REG_FUNC(cellM4vEnc, cellM4vEncEncodeFrame);
	REG_FUNC(cellM4vEnc, cellM4vEncGetAuInfo);
	REG_FUNC(cellM4vEnc, cellM4vEncGetFrameForInput);
	REG_FUNC(cellM4vEnc, cellM4vEncGetLocalDecodedFrame);
	REG_FUNC(cellM4vEnc, cellM4vEncGetResult);
	REG_FUNC(cellM4vEnc, cellM4vEncGetResult2);
	REG_FUNC(cellM4vEnc, cellM4vEncGetStream);
	REG_FUNC(cellM4vEnc, cellM4vEncGetVersion);
	REG_FUNC(cellM4vEnc, cellM4vEncOpen);
	REG_FUNC(cellM4vEnc, cellM4vEncOpenEx);
	REG_FUNC(cellM4vEnc, cellM4vEncOpenExt);
	REG_FUNC(cellM4vEnc, cellM4vEncQueryPresetParameter);
	REG_FUNC(cellM4vEnc, cellM4vEncQueryResource);
	REG_FUNC(cellM4vEnc, cellM4vEncReleaseLocalDecodedFrame);
	REG_FUNC(cellM4vEnc, cellM4vEncReopen);
	REG_FUNC(cellM4vEnc, cellM4vEncSendEncCommand);
	REG_FUNC(cellM4vEnc, cellM4vEncSetEndPoint);
	REG_FUNC(cellM4vEnc, cellM4vEncTermIntercommuner);
	REG_FNID(cellM4vEnc, 0x092B332D, cellM4vEnc_092B332D);
	REG_FNID(cellM4vEnc, 0x0B195433, cellM4vEnc_0B195433);
	REG_FNID(cellM4vEnc, 0x0EC868E9, cellM4vEnc_0EC868E9);
	REG_FNID(cellM4vEnc, 0x507E60D8, cellM4vEnc_507E60D8);
	REG_FNID(cellM4vEnc, 0x7B7E9B4B, cellM4vEnc_7B7E9B4B);
	REG_FNID(cellM4vEnc, 0x92BF1831, cellM4vEnc_92BF1831);
	REG_FNID(cellM4vEnc, 0x95D2B8F2, cellM4vEnc_95D2B8F2);
	REG_FNID(cellM4vEnc, 0xA329CDA3, cellM4vEnc_A329CDA3);
	REG_FNID(cellM4vEnc, 0xA3EDEAC9, cellM4vEnc_A3EDEAC9);
	REG_FNID(cellM4vEnc, 0xAB3B08B2, cellM4vEnc_AB3B08B2);
	REG_FNID(cellM4vEnc, 0xCCFEC845, cellM4vEnc_CCFEC845);
	REG_FNID(cellM4vEnc, 0xFFFC12F5, cellM4vEnc_FFFC12F5);
});
