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
#ifndef SIGNAL_INFO_HEADER
#define SIGNAL_INFO_HEADER

#define NOMINMAX // quill does not compile without this

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <streams.h>
#include <Commctrl.h>
#include <initguid.h>
#include "domain.h"

// {6A505550-28B2-4668-BC2C-461E75A63BC4}
DEFINE_GUID(IID_ISignalInfo,
            0x6a505550, 0x28b2, 0x4668, 0xbc, 0x2c, 0x46, 0x1e, 0x75, 0xa6, 0x3b, 0xc4);

// {4D6B8852-06A6-4997-BC07-3507BB77F748}
DEFINE_GUID(IID_ISignalInfoCB,
            0x4d6b8852, 0x6a6, 0x4997, 0xbc, 0x7, 0x35, 0x7, 0xbb, 0x77, 0xf7, 0x48);


interface __declspec(uuid("4D6B8852-06A6-4997-BC07-3507BB77F748")) ISignalInfoCB
{
	STDMETHOD(Reload)(audio_input_status* payload) = 0;
	STDMETHOD(Reload)(audio_output_status* payload) = 0;
	STDMETHOD(Reload)(video_input_status* payload) = 0;
	STDMETHOD(Reload)(video_output_status* payload) = 0;
	STDMETHOD(Reload)(hdr_status* payload) = 0;
	STDMETHOD(Reload)(device_status* payload) = 0;
	STDMETHOD(Reload)(display_status* payload) = 0;
	STDMETHOD(ReloadV1)(latency_stats* payload) = 0;
	STDMETHOD(ReloadV2)(latency_stats* payload) = 0;
	STDMETHOD(ReloadV3)(latency_stats* payload) = 0;
	STDMETHOD(ReloadVfps)(double* payload) = 0;
	STDMETHOD(ReloadVHeadroom)(video_headroom* payload) = 0;
	STDMETHOD(ReloadA1)(latency_stats* payload) = 0;
	STDMETHOD(ReloadA2)(latency_stats* payload) = 0;
	STDMETHOD(ReloadControls)(const bool& rateEnabled, const bool& profileEnabled, const DWORD& hdr, const DWORD& sdr,
	                          const bool& highThreadPrio, const bool& audioCapture) = 0;
	STDMETHOD(ReloadMetricsControls)(const bool& enabled, const std::string& bindAddress, const DWORD& port,
	                                 const std::string& status) = 0;
	STDMETHOD(Reload)(dv_status* payload) = 0;
	STDMETHOD(ReloadWebControls)(const bool& enabled, const std::string& bindAddress, const DWORD& port,
	                             const std::string& notifyUrl, const std::string& status, const std::string& url,
	                             const std::string& token) = 0;
	// the filter has stopped, called on the thread that stopped it
	STDMETHOD(OnFilterStopped)() = 0;
};

interface __declspec(uuid("6A505550-28B2-4668-BC2C-461E75A63BC4")) ISignalInfo : IUnknown
{
	STDMETHOD(SetCallback)(ISignalInfoCB* cb) = 0;
	STDMETHOD(Reload)() = 0;
	STDMETHOD(GetHDRProfile)(DWORD* profile) = 0;
	STDMETHOD(SetHDRProfile)(DWORD profile) = 0;
	STDMETHOD(GetSDRProfile)(DWORD* profile) = 0;
	STDMETHOD(SetSDRProfile)(DWORD profile) = 0;
	STDMETHOD(IsHdrProfileSwitchEnabled)(bool* enabled) = 0;
	STDMETHOD(SetHdrProfileSwitchEnabled)(bool enabled) = 0;
	STDMETHOD(IsRefreshRateSwitchEnabled)(bool* enabled) = 0;
	STDMETHOD(SetRefreshRateSwitchEnabled)(bool enabled) = 0;
	STDMETHOD(IsHighThreadPriorityEnabled)(bool* enabled) = 0;
	STDMETHOD(SetHighThreadPriorityEnabled)(bool enabled) = 0;
	STDMETHOD(IsAudioCaptureEnabled)(bool* enabled) = 0;
	STDMETHOD(SetAudioCaptureEnabled)(bool enabled) = 0;
	// describe a 12-bit YCbCr 4:2:2 signal without an HDR InfoFrame as LLDV
	STDMETHOD(IsAssumeHdrEnabled)(bool* enabled) = 0;
	STDMETHOD(SetAssumeHdrEnabled)(bool enabled) = 0;
	// describe a 10 or 12-bit BT.2020 signal without an HDR InfoFrame as PQ
	STDMETHOD(IsAssumePqEnabled)(bool* enabled) = 0;
	STDMETHOD(SetAssumePqEnabled)(bool enabled) = 0;
	// the peak brightness used to describe HDR when the signal does not carry it (e.g. LLDV)
	STDMETHOD(GetAssumedPeakNits)(DWORD* nits) = 0;
	STDMETHOD(SetAssumedPeakNits)(DWORD nits) = 0;
	// the speakers that Atmos objects are placed between, see speaker_layout
	STDMETHOD(GetSpeakerLayout)(DWORD* layout) = 0;
	STDMETHOD(SetSpeakerLayout)(DWORD layout) = 0;
	// play a tone from each of those speakers in turn instead of the audio
	STDMETHOD(IsSpeakerTestEnabled)(bool* enabled) = 0;
	STDMETHOD(SetSpeakerTestEnabled)(bool enabled) = 0;
	// how loud it is in dBFS and for how many seconds each speaker plays
	STDMETHOD(GetSpeakerTestTone)(int* level, DWORD* seconds) = 0;
	STDMETHOD(SetSpeakerTestTone)(int level, DWORD seconds) = 0;
	STDMETHOD(IsMetricsEnabled)(bool* enabled) = 0;
	STDMETHOD(SetMetricsEnabled)(bool enabled) = 0;
	STDMETHOD(GetMetricsPort)(DWORD* port) = 0;
	STDMETHOD(SetMetricsPort)(DWORD port) = 0;
	STDMETHOD(GetMetricsBindAddress)(std::wstring* address) = 0;
	STDMETHOD(SetMetricsBindAddress)(const std::wstring& address) = 0;
	STDMETHOD(IsWebEnabled)(bool* enabled) = 0;
	STDMETHOD(SetWebEnabled)(bool enabled) = 0;
	STDMETHOD(GetWebPort)(DWORD* port) = 0;
	STDMETHOD(SetWebPort)(DWORD port) = 0;
	STDMETHOD(GetWebBindAddress)(std::wstring* address) = 0;
	STDMETHOD(SetWebBindAddress)(const std::wstring& address) = 0;
	// replaces the access token, anything using the old one (e.g. Home Assistant) must be updated
	STDMETHOD(NewWebToken)() = 0;
	// where to POST the summary when it changes, empty for nowhere
	STDMETHOD(GetWebNotifyUrl)(std::wstring* url) = 0;
	STDMETHOD(SetWebNotifyUrl)(const std::wstring& url) = 0;
};

class CSignalInfoProp :
	public ISignalInfoCB,
	public CBasePropertyPage
{
public:
	// Provide the way for COM to create a Filter object
	static CUnknown* WINAPI CreateInstance(LPUNKNOWN punk, HRESULT* phr);

	CSignalInfoProp(LPUNKNOWN pUnk, HRESULT* phr);
	~CSignalInfoProp() override;

	HRESULT OnActivate() override;
	HRESULT OnConnect(IUnknown* pUnk) override;
	HRESULT OnDisconnect() override;
	HRESULT OnApplyChanges() override;
	INT_PTR OnReceiveMessage(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) override;
	// ISignalInfoCB
	HRESULT Reload(audio_input_status* payload) override;
	HRESULT Reload(audio_output_status* payload) override;
	HRESULT Reload(video_input_status* payload) override;
	HRESULT Reload(video_output_status* payload) override;
	HRESULT Reload(hdr_status* payload) override;
	HRESULT Reload(device_status* payload) override;
	HRESULT Reload(display_status* payload) override;
	HRESULT ReloadV1(latency_stats* payload) override;
	HRESULT ReloadV2(latency_stats* payload) override;
	HRESULT ReloadV3(latency_stats* payload) override;
	HRESULT ReloadVfps(double* payload) override;
	HRESULT ReloadVHeadroom(video_headroom* payload) override;
	HRESULT ReloadA1(latency_stats* payload) override;
	HRESULT ReloadA2(latency_stats* payload) override;
	HRESULT ReloadControls(const bool& rateEnabled, const bool& profileEnabled, const DWORD& hdr,
	                       const DWORD& sdr, const bool& highThreadPrio, const bool& audioCapture) override;
	HRESULT ReloadMetricsControls(const bool& enabled, const std::string& bindAddress, const DWORD& port,
	                              const std::string& status) override;
	HRESULT Reload(dv_status* payload) override;
	HRESULT ReloadWebControls(const bool& enabled, const std::string& bindAddress, const DWORD& port,
	                          const std::string& notifyUrl, const std::string& status, const std::string& url,
	                          const std::string& token) override;
	HRESULT OnFilterStopped() override;

private:
	// posted to the dialog with a heap allocated std::function<void()> to run on the UI thread
	static constexpr UINT WM_SIGNALINFO_UPDATE = WM_APP + 1;
	// true if the update was posted to (or dropped for want of) the UI thread, false to apply it now
	template <typename F>
	bool PostToUiThread(F&& update);
	void ShowHdrLabels();

	// while the DV tunnel is active the HDR box shows DV status instead
	bool mDvShown{false};
	bool mHaveHdr{false};
	// the web page link (with the token) and the token, for the copy buttons
	std::string mWebUrl;
	std::string mWebToken;
	// set while reloading after a new token so the reload leaves the editable controls as the user left them
	bool mKeepEdits{false};
	void CopyToClipboard(const std::string& text) const;
	hdr_status mLastHdr{};

	// the Bandwidth row shows the estimate and, once the measured frame rate is short of the output rate twice in a
	// row, that frames are being dropped (e.g. a USB device capturing more than its link carries)
	static constexpr double droppingFpsRatio = 0.95;
	double mBandwidth{0.0};
	double mBandwidthUsed{0.0};
	double mExpectedFps{0.0};
	double mMeasuredFps{0.0};
	int mShortMeasurements{0};
	void ShowBandwidth();

	void SetDirty()
	{
		m_bDirty = TRUE;
		if (m_pPageSite)
		{
			m_pPageSite->OnStatusChange(PROPPAGESTATUS_DIRTY);
		}
	}

	ISignalInfo* mSignalInfo = nullptr;
};
#endif
