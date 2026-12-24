#ifndef _WIN32
#error "Windows Spatial Audio can only be built on Windows."
#endif

#include "stdafx.h"

#include "Emu/Audio/WindowsSpatial/spatial_enumerator.h"
#include "Emu/Audio/WindowsSpatial/spatial_util.h"
#include "util/logs.hpp"

#include <wrl/client.h>
#include <Windows.h>
#include <spatialaudioclient.h>

LOG_CHANNEL(spatial_dev_enum);

spatial_enumerator::spatial_enumerator() : win_audio_enumerator(spatial_dev_enum)
{
}

void spatial_enumerator::inspect_endpoint(IMMDevice& endpoint, audio_device& dev)
{
	// Probe whether the endpoint exposes the Windows Spatial Audio renderer
	Microsoft::WRL::ComPtr<ISpatialAudioClient> spatial_client{};
	if (HRESULT hr = endpoint.Activate(__uuidof(ISpatialAudioClient), CLSCTX_INPROC_SERVER, nullptr, reinterpret_cast<void**>(spatial_client.GetAddressOf())); SUCCEEDED(hr))
	{
		AudioObjectType mask = AudioObjectType_None;
		if (HRESULT hr = spatial_client->GetNativeStaticObjectTypeMask(&mask); SUCCEEDED(hr))
		{
			if (mask != AudioObjectType_None)
			{
				dev.name += " (spatial capable)";
			}
		}
		else
		{
			spatial_dev_enum.error("GetNativeStaticObjectTypeMask() failed for device '%s': %s (0x%08x)", dev.name, hresult_to_name(hr), static_cast<u32>(hr));
		}
	}
}
