#include "stdafx.h"
#include "Emu/Cell/PPUModule.h"

LOG_CHANNEL(cellM2AACenc_spurs);

error_code spurs_naacEncClear()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncEncode()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncFlush()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncGetAdifHeader()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncGetBufferRequest()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncGetDelay()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncGetLibraryVersion()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncGetPce()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncInit()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncQueryMemorySize()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncReleaseInstance()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code spurs_naacEncSetPCE()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_10A0D883()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_22A568AF()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_23E72363()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_29E9B27B()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_3FA9D239()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_4B308D69()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_4EE91779()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_5FC1AE9D()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_60F1F761()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_7D0CA860()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_867607D4()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_94026354()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_97511890()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_9FA1B428()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_A6AF1A6C()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_A8E09240()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_BDE15C4C()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_C487F796()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

error_code cellM2AACenc_spurs_E6654A42()
{
	UNIMPLEMENTED_FUNC(cellM2AACenc_spurs);
	return CELL_OK;
}

DECLARE(ppu_module_manager::cellM2AACenc_spurs)("cellM2AACenc_spurs", []()
{
	REG_FNID(cellM2AACenc_spurs, "naacEncClear", spurs_naacEncClear);
	REG_FNID(cellM2AACenc_spurs, "naacEncEncode", spurs_naacEncEncode);
	REG_FNID(cellM2AACenc_spurs, "naacEncFlush", spurs_naacEncFlush);
	REG_FNID(cellM2AACenc_spurs, "naacEncGetAdifHeader", spurs_naacEncGetAdifHeader);
	REG_FNID(cellM2AACenc_spurs, "naacEncGetBufferRequest", spurs_naacEncGetBufferRequest);
	REG_FNID(cellM2AACenc_spurs, "naacEncGetDelay", spurs_naacEncGetDelay);
	REG_FNID(cellM2AACenc_spurs, "naacEncGetLibraryVersion", spurs_naacEncGetLibraryVersion);
	REG_FNID(cellM2AACenc_spurs, "naacEncGetPce", spurs_naacEncGetPce);
	REG_FNID(cellM2AACenc_spurs, "naacEncInit", spurs_naacEncInit);
	REG_FNID(cellM2AACenc_spurs, "naacEncQueryMemorySize", spurs_naacEncQueryMemorySize);
	REG_FNID(cellM2AACenc_spurs, "naacEncReleaseInstance", spurs_naacEncReleaseInstance);
	REG_FNID(cellM2AACenc_spurs, "naacEncSetPCE", spurs_naacEncSetPCE);
	REG_FNID(cellM2AACenc_spurs, 0x10A0D883, cellM2AACenc_spurs_10A0D883);
	REG_FNID(cellM2AACenc_spurs, 0x22A568AF, cellM2AACenc_spurs_22A568AF);
	REG_FNID(cellM2AACenc_spurs, 0x23E72363, cellM2AACenc_spurs_23E72363);
	REG_FNID(cellM2AACenc_spurs, 0x29E9B27B, cellM2AACenc_spurs_29E9B27B);
	REG_FNID(cellM2AACenc_spurs, 0x3FA9D239, cellM2AACenc_spurs_3FA9D239);
	REG_FNID(cellM2AACenc_spurs, 0x4B308D69, cellM2AACenc_spurs_4B308D69);
	REG_FNID(cellM2AACenc_spurs, 0x4EE91779, cellM2AACenc_spurs_4EE91779);
	REG_FNID(cellM2AACenc_spurs, 0x5FC1AE9D, cellM2AACenc_spurs_5FC1AE9D);
	REG_FNID(cellM2AACenc_spurs, 0x60F1F761, cellM2AACenc_spurs_60F1F761);
	REG_FNID(cellM2AACenc_spurs, 0x7D0CA860, cellM2AACenc_spurs_7D0CA860);
	REG_FNID(cellM2AACenc_spurs, 0x867607D4, cellM2AACenc_spurs_867607D4);
	REG_FNID(cellM2AACenc_spurs, 0x94026354, cellM2AACenc_spurs_94026354);
	REG_FNID(cellM2AACenc_spurs, 0x97511890, cellM2AACenc_spurs_97511890);
	REG_FNID(cellM2AACenc_spurs, 0x9FA1B428, cellM2AACenc_spurs_9FA1B428);
	REG_FNID(cellM2AACenc_spurs, 0xA6AF1A6C, cellM2AACenc_spurs_A6AF1A6C);
	REG_FNID(cellM2AACenc_spurs, 0xA8E09240, cellM2AACenc_spurs_A8E09240);
	REG_FNID(cellM2AACenc_spurs, 0xBDE15C4C, cellM2AACenc_spurs_BDE15C4C);
	REG_FNID(cellM2AACenc_spurs, 0xC487F796, cellM2AACenc_spurs_C487F796);
	REG_FNID(cellM2AACenc_spurs, 0xE6654A42, cellM2AACenc_spurs_E6654A42);
});
