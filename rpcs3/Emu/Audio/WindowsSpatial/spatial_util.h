#pragma once

#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include "util/types.hpp"
#include "Utilities/StrFmt.h"

#include <audioclient.h>
#include <spatialaudioclient.h>

struct spatial_hresult
{
	HRESULT error{};
};

// these are common when switching output devices or spatial audio provider
inline std::string hresult_to_name(HRESULT hr)
{
	const auto known = [](HRESULT hr) -> const char*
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
		return nullptr;
	};

	if (const char* name = known(hr))
		return fmt::format("%s (0x%x)", name, static_cast<u32>(hr));

	// I did try passing handle to mmdevapi.dll, but it didn't help
	return fmt::win_error_to_string(hr);
}

template <>
inline void fmt_class_string<spatial_hresult>::format(std::string& out, u64 arg)
{
	fmt::append(out, "%s", hresult_to_name(get_object(arg).error));
}