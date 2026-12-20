/*
 *      Copyright (C) 2025 Matt Khan
 *      https://github.com/3ll3d00d/ezcapture
 *
 * This program is free software: you can redistribute it and/or modify it under the terms of
 * the GNU General Public License as published by the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef MW_CAPTURE_FILTER_HEADER
#define MW_CAPTURE_FILTER_HEADER

#define NOMINMAX // quill does not compile without this

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "capture_filter.h"
#include "modeswitcher.h"
#include "mw_domain.h"
#include "LibMWCapture/MWCapture.h"
#include <set>
#include <string>
#include <vector>

class MWReferenceClock final :
	public CBaseReferenceClock
{
	HCHANNEL mChannel;
	bool mHasDeviceClock;

public:
	MWReferenceClock(HRESULT* phr, HCHANNEL hChannel, bool hasDeviceClock)
		: CBaseReferenceClock(L"MWReferenceClock", nullptr, phr, nullptr),
		mChannel(hChannel),
		mHasDeviceClock(hasDeviceClock)
	{
	}

	REFERENCE_TIME GetPrivateTime() override
	{
		REFERENCE_TIME t;
		if (mHasDeviceClock)
		{
			MWGetDeviceTime(mChannel, &t);
		}
		else
		{
			t = std::chrono::duration_cast<std::chrono::microseconds>(
				std::chrono::high_resolution_clock::now().time_since_epoch()).count() * 10;
		}
		return t;
	}
};

/**
 * Directshow filter which can uses the MWCapture SDK to receive video and audio from a HDMI capture card.
 * Can inject HDR/WCG data if found on the incoming HDMI stream.
 */
class magewell_capture_filter final :
	public hdmi_capture_filter<device_info, video_signal, audio_signal>
{
public:
	// Provide the way for COM to create a Filter object
	static CUnknown* WINAPI CreateInstance(LPUNKNOWN punk, HRESULT* phr);

	HCHANNEL GetChannelHandle() const;

	const GUID& GetPropertyPageClsid() const override { return CLSID_MWCAPTURE_PROPS; }

	bool DecodesAtmos() const override { return true; }

	// web API
	std::string GetWebId() const override;
	std::string GetWebName() const override;

	device_type GetDeviceType() const;

	// estimated usable capture bandwidth of the card's PCIe or USB link in bytes per second, 0 if unknown
	double GetCaptureBandwidth() const;

	void SnapHardwareDetails();

	// Eco only, the fourccs the card accepted a capture in when the filter was created, empty if that is unknown
	const std::vector<DWORD>& GetEcoFourccs() const { return mEcoFourccs; }
	// Eco trace builds only, captures a frame in every candidate format, once per signal, logging what arrives and
	// its timestamp against the device clock. No capture may be running.
	void ProbeEcoFrames(const MWCAP_VIDEO_SIGNAL_STATUS& signal, int bitDepth, int pixelEncoding);

	// Callbacks to update the prop page data
	void OnVideoSignalLoaded(video_signal* vs) override;
	void OnAudioSignalLoaded(audio_signal* as) override;
	// also sends the audio signal, which is not sent otherwise while nothing can be delivered
	void OnHbrStateChanged(hbr_audio_state state, uint32_t attempt, audio_signal* as);
	void OnDeviceUpdated() override;

private:
	// Constructor
	magewell_capture_filter(LPUNKNOWN punk, HRESULT* phr);
	~magewell_capture_filter() override;

	// Eco only, asks the card to start (and stops) a capture in each candidate format
	std::vector<DWORD> ProbeEcoFourccs(int cx, int cy);

	BOOL mInited;
	std::vector<DWORD> mEcoFourccs{};
	std::set<std::string> mEcoProbedSignals{};
};

#endif