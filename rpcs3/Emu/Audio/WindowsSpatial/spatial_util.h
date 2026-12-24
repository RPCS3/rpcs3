#pragma once

#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include <audioclient.h>
#include <spatialaudioclient.h>

#include <string>
#include <system_error>

// these are common when switching output devices or spatial audio provider
inline std::string hresult_to_name(HRESULT hr)
{
	switch (hr)
	{
	STR_CASE(SPTLAUDCLNT_E_DESTROYED);
	STR_CASE(SPTLAUDCLNT_E_STREAM_NOT_STOPPED);
	STR_CASE(SPTLAUDCLNT_E_RESOURCES_INVALIDATED);
	STR_CASE(SPTLAUDCLNT_E_OUT_OF_ORDER);
	STR_CASE(SPTLAUDCLNT_E_NO_MORE_OBJECTS);
	STR_CASE(SPTLAUDCLNT_E_INTERNAL);
	STR_CASE(AUDCLNT_E_DEVICE_INVALIDATED);
	}

	return std::system_category().message(hr);
}
