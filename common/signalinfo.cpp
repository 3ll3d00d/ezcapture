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
#include <functional>
#include <memory>
#include "version.h"
#include "signalinfo.h"
#include "commctrl.h"

#include <corecrt_wstdio.h>
#include <algorithm>
#include <cmath>
#include <vector>

#include "resource.h"

#define CHANNEL_VALID_TO_BINARY_PATTERN L"%c%c%c%c"
#define CHANNEL_VALID_TO_BINARY(val)  \
  ((val) & (0x01 << 3) ? '1' : '0'), \
  ((val) & (0x01 << 2) ? '1' : '0'), \
  ((val) & (0x01 << 1) ? '1' : '0'), \
  ((val) & (0x01 << 0) ? '1' : '0')

constexpr auto to_millis_ratio = 10000.0;

static std::string wstring_to_string(const std::wstring& input)
{
	if (input.empty())
	{
		auto empty = std::string{};
		return empty;
	}
	const auto inputLength = static_cast<int>(input.size());
	// a multibyte code page can need more bytes than there are wide chars so size the output from this
	const int size = WideCharToMultiByte(CP_ACP, 0, input.c_str(), inputLength, nullptr, 0, nullptr, nullptr);
	if (size <= 0)
	{
		auto empty = std::string{};
		return empty;
	}
	std::string output(static_cast<size_t>(size), '\0');
	if (WideCharToMultiByte(CP_ACP, 0, input.c_str(), inputLength, output.data(), size, nullptr, nullptr) <= 0)
	{
		auto empty = std::string{};
		return empty;
	}
	return output;
}

CUnknown* CSignalInfoProp::CreateInstance(LPUNKNOWN punk, HRESULT* phr)
{
	auto pNewObject = new CSignalInfoProp(punk, phr);

	if (pNewObject == nullptr)
	{
		if (phr)
		{
			*phr = E_OUTOFMEMORY;
		}
	}

	return pNewObject;
}

CSignalInfoProp::CSignalInfoProp(LPUNKNOWN pUnk, HRESULT* phr)
	: CBasePropertyPage("SignalInfoProp", pUnk, IDD_PROPPAGE_SIGNAL_INFO, IDS_TITLE)
{
}

CSignalInfoProp::~CSignalInfoProp() = default;


HRESULT CSignalInfoProp::OnActivate()
{
	INITCOMMONCONTROLSEX icc;
	icc.dwSize = sizeof(INITCOMMONCONTROLSEX);
	icc.dwICC = ICC_BAR_CLASSES;
	if (InitCommonControlsEx(&icc) == FALSE)
	{
		return E_FAIL;
	}
	ASSERT(mSignalInfo != nullptr);

	auto version = L"v" EZ_VERSION_STR;
	SendDlgItemMessage(m_Dlg, IDC_SIGNAL_STATUS_FOOTER, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(version));
	return mSignalInfo->Reload();
}

HRESULT CSignalInfoProp::OnConnect(IUnknown* pUnk)
{
	if (pUnk == nullptr)
	{
		return E_POINTER;
	}
	ASSERT(mSignalInfo == nullptr);
	HRESULT hr = pUnk->QueryInterface(&mSignalInfo);
	if (SUCCEEDED(hr))
	{
		mSignalInfo->SetCallback(this);
	}
	return hr;
}

HRESULT CSignalInfoProp::OnDisconnect()
{
	if (mSignalInfo)
	{
		mSignalInfo->SetCallback(nullptr);
		mSignalInfo->Release();
		mSignalInfo = nullptr;
	}
	return S_OK;
}

HRESULT CSignalInfoProp::OnApplyChanges()
{
	WCHAR b1[16];

	SendDlgItemMessage(m_Dlg, IDC_MC_HDR_PROFILE, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
	DWORD hdrProfileId = _wtoi(b1);
	auto hr1 = mSignalInfo->SetHDRProfile(hdrProfileId);

	SendDlgItemMessage(m_Dlg, IDC_MC_SDR_PROFILE, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
	DWORD sdrProfileId = _wtoi(b1);
	auto hr2 = mSignalInfo->SetSDRProfile(sdrProfileId);

	bool switchProfiles = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_SWITCH_MC_PROFILES, BM_GETCHECK, 0, 0));
	auto hr3 = mSignalInfo->SetHdrProfileSwitchEnabled(switchProfiles);

	bool switchRate = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_SWITCH_REFRESH_RATE, BM_GETCHECK, 0, 0));
	auto hr4 = mSignalInfo->SetRefreshRateSwitchEnabled(switchRate);

	bool highPrio = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ENABLE_HIGH_PRIORITY, BM_GETCHECK, 0, 0));
	auto hr5 = mSignalInfo->SetHighThreadPriorityEnabled(highPrio);

	bool enableAudio = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ENABLE_AUDIO, BM_GETCHECK, 0, 0));
	auto hr6 = mSignalInfo->SetAudioCaptureEnabled(enableAudio);

	// only some filters show this option
	auto hrAssumeHdr = S_OK;
	if (GetDlgItem(m_Dlg, IDC_ASSUME_HDR) != nullptr)
	{
		bool assumeHdr = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ASSUME_HDR, BM_GETCHECK, 0, 0));
		hrAssumeHdr = mSignalInfo->SetAssumeHdrEnabled(assumeHdr);
	}
	auto hrAssumePq = S_OK;
	if (GetDlgItem(m_Dlg, IDC_ASSUME_PQ) != nullptr)
	{
		bool assumePq = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ASSUME_PQ, BM_GETCHECK, 0, 0));
		hrAssumePq = mSignalInfo->SetAssumePqEnabled(assumePq);
	}

	SendDlgItemMessage(m_Dlg, IDC_ASSUMED_PEAK, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
	auto hrPeak = mSignalInfo->SetAssumedPeakNits(_wtoi(b1));
	if (hrPeak == E_INVALIDARG)
	{
		WCHAR msg[128];
		_snwprintf_s(msg, _TRUNCATE, L"The assumed peak must be between %u and %u nits", minAssumedPeakNits,
		             maxAssumedPeakNits);
		MessageBoxW(m_Dlg, msg, L"Assumed Peak", MB_OK | MB_ICONWARNING);
	}

	auto hrSpeakers = S_OK;
	if (GetDlgItem(m_Dlg, IDC_ATMOS_SPEAKERS) != nullptr)
	{
		const auto idx = SendDlgItemMessage(m_Dlg, IDC_ATMOS_SPEAKERS, CB_GETCURSEL, 0, 0);
		if (idx >= 0 && idx < static_cast<LRESULT>(std::size(speakerLayouts)))
		{
			hrSpeakers = mSignalInfo->SetSpeakerLayout(speakerLayouts[idx].id);
		}
		mSignalInfo->SetSpeakerTestEnabled(SendDlgItemMessage(m_Dlg, IDC_SPEAKER_TEST, BM_GETCHECK, 0, 0) == BST_CHECKED);
		SendDlgItemMessage(m_Dlg, IDC_TONE_LEVEL, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
		const auto level = _wtoi(b1);
		SendDlgItemMessage(m_Dlg, IDC_TONE_SECONDS, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
		if (const auto hrTone = mSignalInfo->SetSpeakerTestTone(level, _wtoi(b1)); hrTone == E_INVALIDARG)
		{
			WCHAR msg[128];
			_snwprintf_s(msg, _TRUNCATE, L"The test tones must be %d to %d dB and %u to %u seconds", minToneLevel,
			             maxToneLevel, minToneSeconds, maxToneSeconds);
			MessageBoxW(m_Dlg, msg, L"Test Tones", MB_OK | MB_ICONWARNING);
			hrSpeakers = hrTone;
		}
		else if (hrTone != S_OK)
		{
			hrSpeakers = hrTone;
		}
	}

	bool enableMetrics = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ENABLE_METRICS, BM_GETCHECK, 0, 0));
	auto hr7 = mSignalInfo->SetMetricsEnabled(enableMetrics);

	SendDlgItemMessage(m_Dlg, IDC_METRICS_PORT, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
	DWORD metricsPort = _wtoi(b1);
	auto hr8 = mSignalInfo->SetMetricsPort(metricsPort);

	WCHAR bindAddress[64];
	SendDlgItemMessage(m_Dlg, IDC_METRICS_BIND_ADDRESS, WM_GETTEXT, 64, reinterpret_cast<LPARAM>(&bindAddress));
	auto hr9 = mSignalInfo->SetMetricsBindAddress(bindAddress);

	bool enableWeb = static_cast<bool>(SendDlgItemMessage(m_Dlg, IDC_ENABLE_WEB, BM_GETCHECK, 0, 0));
	auto hr10 = mSignalInfo->SetWebEnabled(enableWeb);

	SendDlgItemMessage(m_Dlg, IDC_WEB_PORT, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
	DWORD webPort = _wtoi(b1);
	auto hr11 = mSignalInfo->SetWebPort(webPort);

	WCHAR webBindAddress[64];
	SendDlgItemMessage(m_Dlg, IDC_WEB_BIND_ADDRESS, WM_GETTEXT, 64, reinterpret_cast<LPARAM>(&webBindAddress));
	auto hr12 = mSignalInfo->SetWebBindAddress(webBindAddress);

	WCHAR notifyUrl[256];
	SendDlgItemMessage(m_Dlg, IDC_WEB_NOTIFY_URL, WM_GETTEXT, 256, reinterpret_cast<LPARAM>(&notifyUrl));
	auto hr13 = mSignalInfo->SetWebNotifyUrl(notifyUrl);
	if (hr13 == E_INVALIDARG)
	{
		MessageBoxW(m_Dlg, L"The webhook URL must start with http:// or https://", L"Web API", MB_OK | MB_ICONWARNING);
	}

	// show the outcome (e.g. that a restart is required)
	mSignalInfo->Reload();

	return hr1 == S_OK && hr2 == S_OK && hr3 == S_OK && hr4 == S_OK && hr5 == S_OK && hr6 == S_OK && hr7 == S_OK
	       && hr8 == S_OK && hr9 == S_OK && hr10 == S_OK && hr11 == S_OK && hr12 == S_OK && hr13 == S_OK && hrAssumeHdr == S_OK
	       && hrPeak == S_OK && hrAssumePq == S_OK && hrSpeakers == S_OK
		       ? S_OK
		       : E_FAIL;
}

template <typename F>
bool CSignalInfoProp::PostToUiThread(F&& update)
{
	// the filter calls back from its own threads; updating the dialog from there would block until the UI thread
	// handles the message, which deadlocks when the UI thread is itself waiting on the filter (e.g. stopping the
	// graph with the page open). So off the UI thread the update is copied and posted, the caller never waits.
	const HWND dlg = m_Dlg;
	if (dlg == nullptr)
	{
		return true;
	}
	if (GetWindowThreadProcessId(dlg, nullptr) == GetCurrentThreadId())
	{
		return false;
	}
	auto* fn = new std::function<void()>(std::forward<F>(update));
	if (!PostMessage(dlg, WM_SIGNALINFO_UPDATE, 0, reinterpret_cast<LPARAM>(fn)))
	{
		delete fn;
	}
	return true;
}

HRESULT CSignalInfoProp::OnFilterStopped()
{
	// close the property frame (OleCreatePropertyFrame's modal dialog) so it ends normally: it re-enables its owner
	// and releases the filter. Only a top level, owned dialog is closed so a page embedded in the host's own window
	// is left alone.
	const HWND dlg = m_Dlg;
	if (dlg == nullptr)
	{
		return S_OK;
	}
	const HWND frame = GetAncestor(dlg, GA_ROOT);
	if (frame == nullptr || frame == dlg || GetWindow(frame, GW_OWNER) == nullptr)
	{
		return S_OK;
	}
	WCHAR className[16]{};
	GetClassNameW(frame, className, static_cast<int>(std::size(className)));
	if (wcscmp(className, L"#32770") == 0)
	{
		PostMessage(frame, WM_CLOSE, 0, 0);
	}
	return S_OK;
}

INT_PTR CSignalInfoProp::OnReceiveMessage(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	switch (uMsg)
	{
	case WM_SIGNALINFO_UPDATE:
		{
			const std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(lParam));
			(*fn)();
			return TRUE;
		}
	case WM_COMMAND:
		if (LOWORD(wParam) == IDC_SWITCH_REFRESH_RATE && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsRefreshRateSwitchEnabled(&existing);

			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_SWITCH_MC_PROFILES && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsHdrProfileSwitchEnabled(&existing);

			EnableWindow(GetDlgItem(m_Dlg, IDC_MC_HDR_PROFILE), bFlag);
			EnableWindow(GetDlgItem(m_Dlg, IDC_MC_SDR_PROFILE), bFlag);
			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ENABLE_HIGH_PRIORITY && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsHighThreadPriorityEnabled(&existing);

			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ASSUME_HDR && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsAssumeHdrEnabled(&existing);

			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ASSUME_PQ && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsAssumePqEnabled(&existing);

			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ATMOS_SPEAKERS && HIWORD(wParam) == CBN_SELCHANGE)
		{
			SetDirty();
			return TRUE;
		}
		if (LOWORD(wParam) == IDC_SPEAKER_TEST && HIWORD(wParam) == BN_CLICKED)
		{
			SetDirty();
			return TRUE;
		}
		if ((LOWORD(wParam) == IDC_TONE_LEVEL || LOWORD(wParam) == IDC_TONE_SECONDS) && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, LOWORD(wParam), WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
			int level;
			DWORD seconds;
			mSignalInfo->GetSpeakerTestTone(&level, &seconds);
			// validated on apply as a partly typed value is out of range
			if (_wtoi(b1) != (LOWORD(wParam) == IDC_TONE_LEVEL ? level : static_cast<int>(seconds)))
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ENABLE_AUDIO && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsAudioCaptureEnabled(&existing);

			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ENABLE_METRICS && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsMetricsEnabled(&existing);

			EnableWindow(GetDlgItem(m_Dlg, IDC_METRICS_PORT), bFlag);
			EnableWindow(GetDlgItem(m_Dlg, IDC_METRICS_BIND_ADDRESS), bFlag);
			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_ENABLE_WEB && HIWORD(wParam) == BN_CLICKED)
		{
			bool bFlag = static_cast<bool>(SendDlgItemMessage(m_Dlg, LOWORD(wParam), BM_GETCHECK, 0, 0));
			bool existing;
			mSignalInfo->IsWebEnabled(&existing);

			EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_PORT), bFlag);
			EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_BIND_ADDRESS), bFlag);
			EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_NOTIFY_URL), bFlag);
			if (bFlag != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_WEB_PORT && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, IDC_WEB_PORT, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
			DWORD port = _wtoi(b1);
			if (port > 65535)
			{
				SendDlgItemMessage(m_Dlg, LOWORD(wParam), EM_UNDO, 0, 0);
				return FALSE;
			}
			DWORD existing;
			mSignalInfo->GetWebPort(&existing);
			if (port != 0 && port != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_WEB_BIND_ADDRESS && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR bindAddress[64];
			SendDlgItemMessage(m_Dlg, IDC_WEB_BIND_ADDRESS, WM_GETTEXT, 64, reinterpret_cast<LPARAM>(&bindAddress));
			std::wstring existing;
			mSignalInfo->GetWebBindAddress(&existing);
			if (bindAddress[0] != L'\0' && existing != bindAddress)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_WEB_NOTIFY_URL && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR notifyUrl[256];
			SendDlgItemMessage(m_Dlg, IDC_WEB_NOTIFY_URL, WM_GETTEXT, 256, reinterpret_cast<LPARAM>(&notifyUrl));
			std::wstring existing;
			mSignalInfo->GetWebNotifyUrl(&existing);
			if (existing != notifyUrl)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_WEB_COPY_URL && HIWORD(wParam) == BN_CLICKED)
		{
			CopyToClipboard(mWebUrl);
			return TRUE;
		}
		if (LOWORD(wParam) == IDC_WEB_COPY_TOKEN && HIWORD(wParam) == BN_CLICKED)
		{
			CopyToClipboard(mWebToken);
			return TRUE;
		}
		if (LOWORD(wParam) == IDC_WEB_NEW_TOKEN && HIWORD(wParam) == BN_CLICKED)
		{
			// only replacing a token needs a warning, there is nothing using it yet if there is none
			if (mWebToken.empty()
				|| MessageBoxW(m_Dlg, L"Replace the access token? Anything using the current one, such as Home "
				               L"Assistant, will need the new one. It applies when the filter is next loaded.",
				               L"Web API", MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
			{
				mSignalInfo->NewWebToken();
				// picks up the new token and link without discarding edits that have not been applied yet; the
				// filter calls back on this thread so the flag covers the whole reload
				mKeepEdits = true;
				mSignalInfo->Reload();
				mKeepEdits = false;
			}
			return TRUE;
		}
		if (LOWORD(wParam) == IDC_ASSUMED_PEAK && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, IDC_ASSUMED_PEAK, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
			const DWORD nits = _wtoi(b1);
			DWORD existing;
			mSignalInfo->GetAssumedPeakNits(&existing);
			// validated on apply as a partly typed value is out of range
			if (nits != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_METRICS_PORT && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, IDC_METRICS_PORT, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));
			DWORD port = _wtoi(b1);
			if (port > 65535)
			{
				SendDlgItemMessage(m_Dlg, LOWORD(wParam), EM_UNDO, 0, 0);
				return FALSE;
			}
			DWORD existing;
			mSignalInfo->GetMetricsPort(&existing);
			if (port != 0 && port != existing)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_METRICS_BIND_ADDRESS && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR bindAddress[64];
			SendDlgItemMessage(m_Dlg, IDC_METRICS_BIND_ADDRESS, WM_GETTEXT, 64, reinterpret_cast<LPARAM>(&bindAddress));
			std::wstring existing;
			mSignalInfo->GetMetricsBindAddress(&existing);
			if (bindAddress[0] != L'\0' && existing != bindAddress)
			{
				SetDirty();
				return TRUE;
			}
			return FALSE;
		}
		if (LOWORD(wParam) == IDC_MC_HDR_PROFILE && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, IDC_MC_HDR_PROFILE, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));

			DWORD profileId = _wtoi(b1);
			size_t len = wcslen(b1);
			if (profileId == 0 && (b1[0] != L'0' || len > 1))
			{
				SendDlgItemMessage(m_Dlg, LOWORD(wParam), EM_UNDO, 0, 0);
			}
			else
			{
				DWORD existing;
				mSignalInfo->GetHDRProfile(&existing);

				swprintf_s(b1, L"%d", profileId);
				if (wcslen(b1) != len)
				{
					SendDlgItemMessage(m_Dlg, IDC_MC_HDR_PROFILE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(b1));
				}
				if (profileId != existing)
				{
					SetDirty();
					return TRUE;
				}
			}
			return FALSE;
		}

		if (LOWORD(wParam) == IDC_MC_SDR_PROFILE && HIWORD(wParam) == EN_CHANGE)
		{
			WCHAR b1[16];
			SendDlgItemMessage(m_Dlg, IDC_MC_SDR_PROFILE, WM_GETTEXT, 16, reinterpret_cast<LPARAM>(&b1));

			DWORD profileId = _wtoi(b1);
			size_t len = wcslen(b1);
			if (profileId == 0 && (b1[0] != L'0' || len > 1))
			{
				SendDlgItemMessage(m_Dlg, LOWORD(wParam), EM_UNDO, 0, 0);
			}
			else
			{
				DWORD existing;
				mSignalInfo->GetSDRProfile(&existing);
				swprintf_s(b1, L"%d", profileId);
				if (wcslen(b1) != len)
				{
					SendDlgItemMessage(m_Dlg, IDC_MC_SDR_PROFILE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(b1));
				}
				if (profileId != existing)
				{
					SetDirty();
					return TRUE;
				}
			}
			return FALSE;
		}
		break;
	}
	return CBasePropertyPage::OnReceiveMessage(hwnd, uMsg, wParam, lParam);
}

HRESULT CSignalInfoProp::Reload(audio_input_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[28];
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->audioInStatus ? "LOCKED" : "NONE");
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_SIGNAL_STATUS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->audioInIsPcm ? "Y" : "N");
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_PCM, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d bit", payload->audioInBitDepth);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_BIT_DEPTH, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, CHANNEL_VALID_TO_BINARY_PATTERN,
	             CHANNEL_VALID_TO_BINARY(payload->audioInChannelPairs));
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_CH_MASK, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%#04x", payload->audioInChannelMap);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_CH_MAP, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d Hz", payload->audioInFs);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_FS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%#02x", payload->audioInLfeLevel);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_IN_LFE_LEVEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(audio_output_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[40];
	_snwprintf_s(buffer, _TRUNCATE, L"%hs",
	             (!payload->audioOutNote.empty() ? payload->audioOutNote
		             : payload->audioOutFromMat ? payload->audioOutCodec + " (Dolby MAT)"
		             : payload->audioOutCodec).c_str());
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_CODEC, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d bit", payload->audioOutBitDepth);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_BIT_DEPTH, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d", payload->audioOutChannelCount);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_CH_COUNT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->audioOutChannelLayout.c_str());
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_CH_LAYOUT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d Hz", payload->audioOutFs);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_FS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%d dB", payload->audioOutLfeOffset);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_LFE_LEVEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->audioOutLfeChannelIndex == -1)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"No LFE");
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%d", payload->audioOutLfeChannelIndex);
	}
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_LFE_CH, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->audioOutCodec == "PCM" || payload->audioOutCodec.empty())
	{
		_snwprintf_s(buffer, _TRUNCATE, L"N/A");
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%d", payload->audioOutDataBurstSize);
	}
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_OUT_BURST_SZ, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(video_input_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[28];
	_snwprintf_s(buffer, _TRUNCATE, L"%d x %d (%d:%d) %d bit", payload->inX, payload->inY, payload->inAspectX,
	             payload->inAspectY, payload->inBitDepth);
	SendDlgItemMessage(m_Dlg, IDC_IN_DIMENSIONS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f Hz", payload->inFps);
	SendDlgItemMessage(m_Dlg, IDC_IN_FPS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%lld", payload->inFrameDuration);
	SendDlgItemMessage(m_Dlg, IDC_IN_FRAME_DUR, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->inPixelClockMhz > 0.0)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%.3f MHz (%d x %d)", payload->inPixelClockMhz, payload->inTotalX,
		             payload->inTotalY);
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"N/A");
	}
	SendDlgItemMessage(m_Dlg, IDC_IN_PIXEL_CLOCK, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->inColourFormat.c_str());
	SendDlgItemMessage(m_Dlg, IDC_IN_CF, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->inQuantisation.c_str());
	SendDlgItemMessage(m_Dlg, IDC_IN_QUANTISATION, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->inSaturation.c_str());
	SendDlgItemMessage(m_Dlg, IDC_IN_SATURATION, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->inPixelLayout.c_str());
	SendDlgItemMessage(m_Dlg, IDC_IN_PIXEL_LAYOUT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->signalStatus.c_str());
	SendDlgItemMessage(m_Dlg, IDC_SIGNAL_STATUS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(video_output_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[28];
	_snwprintf_s(buffer, _TRUNCATE, L"%d x %d (%d:%d) %d bit", payload->outX, payload->outY, payload->outAspectX,
	             payload->outAspectY, payload->outBitDepth);
	SendDlgItemMessage(m_Dlg, IDC_OUT_DIMENSIONS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f Hz", payload->outFps);
	SendDlgItemMessage(m_Dlg, IDC_OUT_FPS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->outFps != mExpectedFps)
	{
		// the measured rate covers the old format until the next measurement
		mExpectedFps = payload->outFps;
		mShortMeasurements = 0;
		ShowBandwidth();
	}
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->outColourFormat.c_str());
	SendDlgItemMessage(m_Dlg, IDC_OUT_CF, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->outQuantisation.c_str());
	SendDlgItemMessage(m_Dlg, IDC_OUT_QUANTISATION, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->outSaturation.c_str());
	SendDlgItemMessage(m_Dlg, IDC_OUT_SATURATION, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs / %hs", payload->outSubsampling.c_str(), payload->outPixelStructure.c_str());
	SendDlgItemMessage(m_Dlg, IDC_OUT_PIXEL_LAYOUT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->outTransferFunction.c_str());
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_OUT_TF, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(hdr_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	mLastHdr = *payload;
	mHaveHdr = true;
	if (mDvShown)
	{
		return S_OK;
	}
	WCHAR buffer[28];
	if (payload->hdrOn)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f x %.4f", payload->hdrPrimaryRX, payload->hdrPrimaryRY);
		SendDlgItemMessage(m_Dlg, IDC_HDR_RED, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f x %.4f", payload->hdrPrimaryGX, payload->hdrPrimaryGY);
		SendDlgItemMessage(m_Dlg, IDC_HDR_GREEN, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f x %.4f", payload->hdrPrimaryBX, payload->hdrPrimaryBY);
		SendDlgItemMessage(m_Dlg, IDC_HDR_BLUE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f x %.4f", payload->hdrWpX, payload->hdrWpY);
		SendDlgItemMessage(m_Dlg, IDC_HDR_WHITE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f / %.1f", payload->hdrMinDML, payload->hdrMaxDML);
		SendDlgItemMessage(m_Dlg, IDC_HDR_DML, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.1f", payload->hdrMaxCLL);
		SendDlgItemMessage(m_Dlg, IDC_HDR_MAX_CLL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		_snwprintf_s(buffer, _TRUNCATE, L"%.1f", payload->hdrMaxFALL);
		SendDlgItemMessage(m_Dlg, IDC_HDR_MAX_FALL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"SDR");
		SendDlgItemMessage(m_Dlg, IDC_HDR_RED, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_GREEN, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_BLUE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_WHITE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_DML, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_MAX_CLL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		SendDlgItemMessage(m_Dlg, IDC_HDR_MAX_FALL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	}
	return S_OK;
}

namespace
{
	// SMPTE ST 2084, 12-bit code value to cd/m2
	double pq_to_nits(uint16_t pq)
	{
		constexpr double m1 = 2610.0 / 16384.0;
		constexpr double m2 = 2523.0 / 4096.0 * 128.0;
		constexpr double c1 = 3424.0 / 4096.0;
		constexpr double c2 = 2413.0 / 4096.0 * 32.0;
		constexpr double c3 = 2392.0 / 4096.0 * 32.0;
		const double ep = std::pow(std::clamp(pq / 4095.0, 0.0, 1.0), 1.0 / m2);
		return 10000.0 * std::pow(std::max(ep - c1, 0.0) / (c2 - c3 * ep), 1.0 / m1);
	}

	void set_text(HWND dlg, int id, const wchar_t* text)
	{
		SendDlgItemMessage(dlg, id, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text));
	}
}

void CSignalInfoProp::ShowHdrLabels()
{
	set_text(m_Dlg, IDC_HDR_RED_LABEL, L"Red");
	set_text(m_Dlg, IDC_HDR_GREEN_LABEL, L"Green");
	set_text(m_Dlg, IDC_HDR_BLUE_LABEL, L"Blue");
	set_text(m_Dlg, IDC_HDR_WHITE_LABEL, L"White");
	set_text(m_Dlg, IDC_HDR_DML_LABEL, L"DML");
	set_text(m_Dlg, IDC_HDR_MAX_FALL_LABEL, L"MaxFALL");
	set_text(m_Dlg, IDC_HDR_MAX_CLL_LABEL, L"MaxCLL");
}

HRESULT CSignalInfoProp::Reload(dv_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	const auto state = payload->state;
	if (state == DV_INACTIVE || state == DV_SEARCHING)
	{
		set_text(m_Dlg, IDC_HDR_BOX, state == DV_SEARCHING ? L"HDR (Dolby Vision: not detected)" : L"HDR");
		if (mDvShown)
		{
			mDvShown = false;
			ShowHdrLabels();
			if (mHaveHdr)
			{
				auto last = mLastHdr;
				Reload(&last);
			}
		}
		return S_OK;
	}

	mDvShown = true;
	WCHAR buffer[64];
	if (state == DV_LLDV)
	{
		// LLDV is sent to the renderer as HDR (PQ) with synthesised static metadata, show where that came from
		set_text(m_Dlg, IDC_HDR_BOX, L"HDR (Dolby Vision LLDV)");
		set_text(m_Dlg, IDC_HDR_RED_LABEL, L"Status");
		set_text(m_Dlg, IDC_HDR_GREEN_LABEL, L"Range");
		set_text(m_Dlg, IDC_HDR_BLUE_LABEL, L"Signal");
		set_text(m_Dlg, IDC_HDR_WHITE_LABEL, L"Peak");
		set_text(m_Dlg, IDC_HDR_DML_LABEL, L"VSIF");
		set_text(m_Dlg, IDC_HDR_MAX_FALL_LABEL, L"Aux");
		set_text(m_Dlg, IDC_HDR_MAX_CLL_LABEL, L"Sent as");

		set_text(m_Dlg, IDC_HDR_RED, payload->lldvAssumed ? L"LLDV, assumed from signal" : L"LLDV, source tone mapped");
		set_text(m_Dlg, IDC_HDR_GREEN, payload->fullRange ? L"Full" : L"Limited");
		const auto* encoding = payload->lldvPixelEncoding == YUV_422
			                       ? L"4:2:2"
			                       : payload->lldvPixelEncoding == YUV_444
			                       ? L"4:4:4"
			                       : payload->lldvPixelEncoding == YUV_420
			                       ? L"4:2:0"
			                       : L"RGB";
		_snwprintf_s(buffer, _TRUNCATE, L"%u-bit %s PQ BT.2020", static_cast<unsigned>(payload->lldvBitDepth),
		             encoding);
		set_text(m_Dlg, IDC_HDR_BLUE, buffer);
		_snwprintf_s(buffer, _TRUNCATE, L"%.0f nits (%s)", payload->lldvPeakNits,
		             payload->lldvBacklightMetadata ? L"from VSIF" : L"configured");
		set_text(m_Dlg, IDC_HDR_WHITE, buffer);
		if (payload->lldvAssumed)
		{
			_snwprintf_s(buffer, _TRUNCATE, L"not readable by card");
		}
		else if (payload->lldvBacklightMetadata)
		{
			_snwprintf_s(buffer, _TRUNCATE, L"backlight md, max PQ %u", static_cast<unsigned>(payload->lldvEffectiveMaxPq));
		}
		else
		{
			_snwprintf_s(buffer, _TRUNCATE, L"no backlight md");
		}
		set_text(m_Dlg, IDC_HDR_DML, buffer);
		if (payload->lldvAssumed)
		{
			_snwprintf_s(buffer, _TRUNCATE, L"-");
		}
		else
		{
			_snwprintf_s(buffer, _TRUNCATE, L"mode %u, v%u, debug %u", static_cast<unsigned>(payload->lldvAuxRunMode),
			             static_cast<unsigned>(payload->lldvAuxVersion), static_cast<unsigned>(payload->lldvAuxDebug));
		}
		set_text(m_Dlg, IDC_HDR_MAX_FALL, buffer);
		_snwprintf_s(buffer, _TRUNCATE, L"HDR10, MaxCLL %.0f", payload->lldvPeakNits);
		set_text(m_Dlg, IDC_HDR_MAX_CLL, buffer);
		return S_OK;
	}
	set_text(m_Dlg, IDC_HDR_BOX, L"Dolby Vision");
	set_text(m_Dlg, IDC_HDR_RED_LABEL, L"Status");
	set_text(m_Dlg, IDC_HDR_GREEN_LABEL, L"Range");
	set_text(m_Dlg, IDC_HDR_BLUE_LABEL, L"Source");
	set_text(m_Dlg, IDC_HDR_WHITE_LABEL, L"L1 nits");
	set_text(m_Dlg, IDC_HDR_DML_LABEL, L"Metadata");
	set_text(m_Dlg, IDC_HDR_MAX_FALL_LABEL, L"Rejected");
	set_text(m_Dlg, IDC_HDR_MAX_CLL_LABEL, L"CRC");

	set_text(m_Dlg, IDC_HDR_RED, state == DV_LOCKED
		                             ? L"Locked"
		                             : state == DV_NO_METADATA
		                             ? L"Locked, no metadata"
		                             : L"Renderer rejected P210");
	if (payload->metadataValid)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%s, colour space %u", payload->fullRange ? L"Full" : L"Limited",
		             static_cast<unsigned>(payload->colourSpace));
		set_text(m_Dlg, IDC_HDR_GREEN, buffer);
		_snwprintf_s(buffer, _TRUNCATE, L"%.4f - %.0f nits", pq_to_nits(payload->sourceMinPq),
		             pq_to_nits(payload->sourceMaxPq));
		set_text(m_Dlg, IDC_HDR_BLUE, buffer);
	}
	else
	{
		set_text(m_Dlg, IDC_HDR_GREEN, L"-");
		set_text(m_Dlg, IDC_HDR_BLUE, L"-");
	}
	if (payload->metadataValid && payload->hasL1)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%.2f / %.1f / %.0f", pq_to_nits(payload->l1MinPq),
		             pq_to_nits(payload->l1AvgPq), pq_to_nits(payload->l1MaxPq));
		set_text(m_Dlg, IDC_HDR_WHITE, buffer);
	}
	else
	{
		set_text(m_Dlg, IDC_HDR_WHITE, L"-");
	}
	_snwprintf_s(buffer, _TRUNCATE, L"%zu bytes / %zu pkts", payload->metadataBytes, payload->packets);
	set_text(m_Dlg, IDC_HDR_DML, buffer);
	_snwprintf_s(buffer, _TRUNCATE, L"%llu of %llu", payload->rejectedFrames, payload->frames);
	set_text(m_Dlg, IDC_HDR_MAX_FALL, buffer);
	_snwprintf_s(buffer, _TRUNCATE, L"%llu bad, %llu fixed", payload->crcFailedCopies, payload->recoveredPackets);
	set_text(m_Dlg, IDC_HDR_MAX_CLL, buffer);
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(device_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	if (!payload->deviceDesc.empty())
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%hs", payload->deviceDesc.c_str());
		SendDlgItemMessage(m_Dlg, IDC_DEVICE_ID, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	}
	_snwprintf_s(buffer, _TRUNCATE, L"%.1f C", payload->temperature);
	SendDlgItemMessage(m_Dlg, IDC_TEMP, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->protocol == USB)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%hs", usbSpeedName(payload->linkSpeed, true).c_str());
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"Gen %lld.0", payload->linkSpeed);
	}
	SendDlgItemMessage(m_Dlg, IDC_LINKSPEED, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	if (payload->linkWidth > 0)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%lld.0x", payload->linkWidth);
		SendDlgItemMessage(m_Dlg, IDC_LINKWIDTH, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		ShowWindow(GetDlgItem(m_Dlg, IDC_LINKWIDTH_LABEL), SW_SHOW);
		ShowWindow(GetDlgItem(m_Dlg, IDC_LINKWIDTH), SW_SHOW);
	}
	else
	{
		ShowWindow(GetDlgItem(m_Dlg, IDC_LINKWIDTH_LABEL), SW_HIDE);
		ShowWindow(GetDlgItem(m_Dlg, IDC_LINKWIDTH), SW_HIDE);
	}
	if (payload->maxPayloadSize > 0)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%d / %d", payload->maxPayloadSize, payload->maxReadRequestSize);
		SendDlgItemMessage(m_Dlg, IDC_PCIE_MPS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		ShowWindow(GetDlgItem(m_Dlg, IDC_PCIE_MPS_LABEL), SW_SHOW);
		ShowWindow(GetDlgItem(m_Dlg, IDC_PCIE_MPS), SW_SHOW);
	}
	else
	{
		ShowWindow(GetDlgItem(m_Dlg, IDC_PCIE_MPS_LABEL), SW_HIDE);
		ShowWindow(GetDlgItem(m_Dlg, IDC_PCIE_MPS), SW_HIDE);
	}
	mBandwidth = payload->bandwidth;
	mBandwidthUsed = payload->bandwidthUsed;
	ShowBandwidth();
	if (payload->fanSpeed > 0)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%d", payload->fanSpeed);
		SendDlgItemMessage(m_Dlg, IDC_FAN, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		ShowWindow(GetDlgItem(m_Dlg, IDC_FAN), SW_SHOW);
		ShowWindow(GetDlgItem(m_Dlg, IDC_FAN_LABEL), SW_SHOW);
	}
	else
	{
		ShowWindow(GetDlgItem(m_Dlg, IDC_FAN_LABEL), SW_HIDE);
		ShowWindow(GetDlgItem(m_Dlg, IDC_FAN), SW_HIDE);
	}
	return S_OK;
}

HRESULT CSignalInfoProp::Reload(display_status* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { Reload(&p); }))
	{
		return S_OK;
	}
	if (!payload->status.empty())
	{
		WCHAR buffer[256];
		_snwprintf_s(buffer, _TRUNCATE, L"%ls", payload->status.c_str());
		SendDlgItemMessage(m_Dlg, IDC_DISPLAY, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	}
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadV1(latency_stats* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadV1(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f / %.3f / %.3f ms", static_cast<double>(payload->min) / to_millis_ratio,
	             payload->mean / to_millis_ratio, static_cast<double>(payload->max) / to_millis_ratio);
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_CAP_LAT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

	_snwprintf(buffer, _TRUNCATE, L"%hs", payload->name.c_str());
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_CAP_LAT_LABEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadV2(latency_stats* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadV2(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f / %.3f / %.3f ms", static_cast<double>(payload->min) / to_millis_ratio,
	             payload->mean / to_millis_ratio, static_cast<double>(payload->max) / to_millis_ratio);
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_CONV_LAT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

	_snwprintf(buffer, _TRUNCATE, L"%hs", payload->name.c_str());
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_CONV_LAT_LABEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadV3(latency_stats* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadV3(&p); }))
	{
		return S_OK;
	}
	if (payload->name.empty())
	{
		ShowWindow(GetDlgItem(m_Dlg, IDC_VIDEO_ALLOC_LAT), SW_HIDE);
		ShowWindow(GetDlgItem(m_Dlg, IDC_VIDEO_ALLOC_LAT_LABEL), SW_HIDE);
	}
	else
	{
		WCHAR buffer[256];
		_snwprintf_s(buffer, _TRUNCATE, L"%.3f / %.3f / %.3f ms", static_cast<double>(payload->min) / to_millis_ratio,
			payload->mean / to_millis_ratio, static_cast<double>(payload->max) / to_millis_ratio);
		SendDlgItemMessage(m_Dlg, IDC_VIDEO_ALLOC_LAT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

		_snwprintf(buffer, _TRUNCATE, L"%hs", payload->name.c_str());
		SendDlgItemMessage(m_Dlg, IDC_VIDEO_ALLOC_LAT_LABEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

		ShowWindow(GetDlgItem(m_Dlg, IDC_VIDEO_ALLOC_LAT), SW_SHOW);
		ShowWindow(GetDlgItem(m_Dlg, IDC_VIDEO_ALLOC_LAT_LABEL), SW_SHOW);
}
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadVHeadroom(video_headroom* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadVHeadroom(&p); }))
	{
		return S_OK;
	}
	// frame interval - time the pin thread is busy with a frame = what is left, negative means frames are dropped
	WCHAR buffer[256];
	if (payload->intervalMs > 0.0 && payload->busyMeanMs > 0.0)
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%.1f - %.1f = %.1f ms (worst %.1f)", payload->intervalMs,
		             payload->busyMeanMs, payload->intervalMs - payload->busyMeanMs,
		             payload->intervalMs - payload->busyMaxMs);
	}
	else
	{
		_snwprintf_s(buffer, _TRUNCATE, L"?");
	}
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_HEADROOM, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadVfps(double* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadVfps(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f Hz", *payload);
	SendDlgItemMessage(m_Dlg, IDC_VIDEO_FPS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

	mMeasuredFps = *payload;
	if (mExpectedFps > 0.0 && mMeasuredFps > 0.0 && mMeasuredFps < mExpectedFps * droppingFpsRatio)
	{
		++mShortMeasurements;
	}
	else
	{
		mShortMeasurements = 0;
	}
	ShowBandwidth();
	return S_OK;
}

void CSignalInfoProp::ShowBandwidth()
{
	WCHAR buffer[128];
	int len;
	if (mBandwidth > 0.0 && mBandwidthUsed > 0.0)
	{
		len = _snwprintf_s(buffer, _TRUNCATE, L"%.0f / %.0f MB/s (%.0f%%)", mBandwidthUsed / 1e6, mBandwidth / 1e6,
		                   100.0 * mBandwidthUsed / mBandwidth);
	}
	else if (mBandwidth > 0.0)
	{
		len = _snwprintf_s(buffer, _TRUNCATE, L"%.0f MB/s available", mBandwidth / 1e6);
	}
	else if (mBandwidthUsed > 0.0)
	{
		len = _snwprintf_s(buffer, _TRUNCATE, L"%.0f MB/s", mBandwidthUsed / 1e6);
	}
	else
	{
		len = _snwprintf_s(buffer, _TRUNCATE, L"?");
	}
	// one short measurement can straddle a format change, two in a row means frames really are missing
	if (mShortMeasurements >= 2 && len > 0)
	{
		_snwprintf_s(buffer + len, std::size(buffer) - len, _TRUNCATE, L"\nDropping: %.1f of %.1f fps", mMeasuredFps,
		             mExpectedFps);
	}
	SendDlgItemMessage(m_Dlg, IDC_BANDWIDTH, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
}

HRESULT CSignalInfoProp::ReloadA1(latency_stats* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadA1(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f / %.3f / %.3f ms", static_cast<double>(payload->min) / to_millis_ratio,
	             payload->mean / to_millis_ratio, static_cast<double>(payload->max) / to_millis_ratio);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_CAP_LAT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

	_snwprintf(buffer, _TRUNCATE, L"%hs", payload->name.c_str());
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_CAP_LAT_LABEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadA2(latency_stats* payload)
{
	if (PostToUiThread([this, p = *payload]() mutable { ReloadA2(&p); }))
	{
		return S_OK;
	}
	WCHAR buffer[256];
	_snwprintf_s(buffer, _TRUNCATE, L"%.3f / %.3f / %.3f ms", static_cast<double>(payload->min) / to_millis_ratio,
	             payload->mean / to_millis_ratio, static_cast<double>(payload->max) / to_millis_ratio);
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_ALLOC_LAT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));

	_snwprintf(buffer, _TRUNCATE, L"%hs", payload->name.c_str());
	SendDlgItemMessage(m_Dlg, IDC_AUDIO_ALLOC_LAT_LABEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	return S_OK;
}

HRESULT CSignalInfoProp::ReloadControls(const bool& rateEnabled, const bool& profileEnabled, const DWORD& hdr,
                                        const DWORD& sdr, const bool& highThreadPrio, const bool& audioCapture)
{
	if (PostToUiThread([this, rateEnabled, profileEnabled, hdr, sdr, highThreadPrio, audioCapture] { ReloadControls(rateEnabled, profileEnabled, hdr, sdr, highThreadPrio, audioCapture); }))
	{
		return S_OK;
	}
	if (mKeepEdits)
	{
		return S_OK;
	}
	WCHAR buffer[8];

	_snwprintf_s(buffer, _TRUNCATE, L"%d", hdr);
	SendDlgItemMessage(m_Dlg, IDC_MC_HDR_PROFILE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	EnableWindow(GetDlgItem(m_Dlg, IDC_MC_HDR_PROFILE), profileEnabled);
	SendDlgItemMessage(m_Dlg, IDC_MC_HDR_PROFILE_SPIN, UDM_SETRANGE32, 0, 1000);

	_snwprintf_s(buffer, _TRUNCATE, L"%d", sdr);
	SendDlgItemMessage(m_Dlg, IDC_MC_SDR_PROFILE, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	EnableWindow(GetDlgItem(m_Dlg, IDC_MC_SDR_PROFILE), profileEnabled);
	SendDlgItemMessage(m_Dlg, IDC_MC_SDR_PROFILE_SPIN, UDM_SETRANGE32, 0, 1000);

	SendDlgItemMessage(m_Dlg, IDC_SWITCH_MC_PROFILES, BM_SETCHECK, profileEnabled, 0);
	SendDlgItemMessage(m_Dlg, IDC_SWITCH_REFRESH_RATE, BM_SETCHECK, rateEnabled, 0);
	SendDlgItemMessage(m_Dlg, IDC_ENABLE_HIGH_PRIORITY, BM_SETCHECK, highThreadPrio, 0);
	SendDlgItemMessage(m_Dlg, IDC_ENABLE_AUDIO, BM_SETCHECK, audioCapture, 0);
	if (bool assumeHdr; mSignalInfo != nullptr && SUCCEEDED(mSignalInfo->IsAssumeHdrEnabled(&assumeHdr)))
	{
		SendDlgItemMessage(m_Dlg, IDC_ASSUME_HDR, BM_SETCHECK, assumeHdr, 0);
	}
	if (bool assumePq; mSignalInfo != nullptr && SUCCEEDED(mSignalInfo->IsAssumePqEnabled(&assumePq)))
	{
		SendDlgItemMessage(m_Dlg, IDC_ASSUME_PQ, BM_SETCHECK, assumePq, 0);
	}
	if (DWORD nits; mSignalInfo != nullptr && SUCCEEDED(mSignalInfo->GetAssumedPeakNits(&nits)))
	{
		_snwprintf_s(buffer, _TRUNCATE, L"%u", nits);
		SendDlgItemMessage(m_Dlg, IDC_ASSUMED_PEAK, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	}
	// only some filters show this option
	if (GetDlgItem(m_Dlg, IDC_ATMOS_SPEAKERS) != nullptr && mSignalInfo != nullptr)
	{
		if (SendDlgItemMessage(m_Dlg, IDC_ATMOS_SPEAKERS, CB_GETCOUNT, 0, 0) == 0)
		{
			for (const auto& l : speakerLayouts)
			{
				_snwprintf_s(buffer, _TRUNCATE, L"%hs", l.name);
				SendDlgItemMessage(m_Dlg, IDC_ATMOS_SPEAKERS, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buffer));
			}
		}
		if (DWORD layout; SUCCEEDED(mSignalInfo->GetSpeakerLayout(&layout)))
		{
			for (size_t i = 0; i < std::size(speakerLayouts); ++i)
			{
				if (speakerLayouts[i].id == layout)
				{
					SendDlgItemMessage(m_Dlg, IDC_ATMOS_SPEAKERS, CB_SETCURSEL, i, 0);
				}
			}
		}
		if (bool test; SUCCEEDED(mSignalInfo->IsSpeakerTestEnabled(&test)))
		{
			SendDlgItemMessage(m_Dlg, IDC_SPEAKER_TEST, BM_SETCHECK, test, 0);
		}
		int level;
		if (DWORD seconds; SUCCEEDED(mSignalInfo->GetSpeakerTestTone(&level, &seconds)))
		{
			_snwprintf_s(buffer, _TRUNCATE, L"%d", level);
			SendDlgItemMessage(m_Dlg, IDC_TONE_LEVEL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
			_snwprintf_s(buffer, _TRUNCATE, L"%u", seconds);
			SendDlgItemMessage(m_Dlg, IDC_TONE_SECONDS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		}
	}

	return S_OK;
}

HRESULT CSignalInfoProp::ReloadWebControls(const bool& enabled, const std::string& bindAddress, const DWORD& port,
                                           const std::string& notifyUrl, const std::string& status,
                                           const std::string& url, const std::string& token)
{
	if (PostToUiThread([this, enabled, bindAddress, port, notifyUrl, status, url, token]
	{
		ReloadWebControls(enabled, bindAddress, port, notifyUrl, status, url, token);
	}))
	{
		return S_OK;
	}
	mWebUrl = url;
	mWebToken = token;

	if (!mKeepEdits)
	{
		WCHAR addressBuffer[64];
		_snwprintf_s(addressBuffer, _TRUNCATE, L"%hs", bindAddress.c_str());
		SendDlgItemMessage(m_Dlg, IDC_WEB_BIND_ADDRESS, EM_SETLIMITTEXT, 63, 0);
		SendDlgItemMessage(m_Dlg, IDC_WEB_BIND_ADDRESS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(addressBuffer));
		EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_BIND_ADDRESS), enabled);

		WCHAR buffer[8];
		_snwprintf_s(buffer, _TRUNCATE, L"%d", port);
		SendDlgItemMessage(m_Dlg, IDC_WEB_PORT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
		EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_PORT), enabled);
		SendDlgItemMessage(m_Dlg, IDC_ENABLE_WEB, BM_SETCHECK, enabled, 0);

		WCHAR notifyBuffer[256];
		_snwprintf_s(notifyBuffer, _TRUNCATE, L"%hs", notifyUrl.c_str());
		SendDlgItemMessage(m_Dlg, IDC_WEB_NOTIFY_URL, EM_SETLIMITTEXT, 255, 0);
		SendDlgItemMessage(m_Dlg, IDC_WEB_NOTIFY_URL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(notifyBuffer));
		EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_NOTIFY_URL), enabled);
	}

	WCHAR urlBuffer[256];
	_snwprintf_s(urlBuffer, _TRUNCATE, L"%hs", url.c_str());
	SendDlgItemMessage(m_Dlg, IDC_WEB_URL, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(urlBuffer));
	EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_COPY_URL), !url.empty());
	EnableWindow(GetDlgItem(m_Dlg, IDC_WEB_COPY_TOKEN), !token.empty());

	WCHAR statusBuffer[256];
	_snwprintf_s(statusBuffer, _TRUNCATE, L"%hs", status.c_str());
	SendDlgItemMessage(m_Dlg, IDC_WEB_STATUS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(statusBuffer));
	return S_OK;
}

void CSignalInfoProp::CopyToClipboard(const std::string& text) const
{
	if (text.empty() || !OpenClipboard(m_Dlg))
	{
		return;
	}
	EmptyClipboard();
	if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, text.size() + 1))
	{
		if (auto* dst = static_cast<char*>(GlobalLock(mem)))
		{
			memcpy(dst, text.c_str(), text.size() + 1);
			GlobalUnlock(mem);
			if (SetClipboardData(CF_TEXT, mem) == nullptr)
			{
				GlobalFree(mem);
			}
		}
		else
		{
			GlobalFree(mem);
		}
	}
	CloseClipboard();
}

HRESULT CSignalInfoProp::ReloadMetricsControls(const bool& enabled, const std::string& bindAddress, const DWORD& port,
                                               const std::string& status)
{
	if (PostToUiThread([this, enabled, bindAddress, port, status] { ReloadMetricsControls(enabled, bindAddress, port, status); }))
	{
		return S_OK;
	}
	if (mKeepEdits)
	{
		return S_OK;
	}
	WCHAR addressBuffer[64];
	_snwprintf_s(addressBuffer, _TRUNCATE, L"%hs", bindAddress.c_str());
	SendDlgItemMessage(m_Dlg, IDC_METRICS_BIND_ADDRESS, EM_SETLIMITTEXT, 63, 0);
	SendDlgItemMessage(m_Dlg, IDC_METRICS_BIND_ADDRESS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(addressBuffer));
	EnableWindow(GetDlgItem(m_Dlg, IDC_METRICS_BIND_ADDRESS), enabled);

	WCHAR buffer[8];
	_snwprintf_s(buffer, _TRUNCATE, L"%d", port);
	SendDlgItemMessage(m_Dlg, IDC_METRICS_PORT, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(buffer));
	EnableWindow(GetDlgItem(m_Dlg, IDC_METRICS_PORT), enabled);
	SendDlgItemMessage(m_Dlg, IDC_ENABLE_METRICS, BM_SETCHECK, enabled, 0);

	WCHAR statusBuffer[128];
	_snwprintf_s(statusBuffer, _TRUNCATE, L"%hs", status.c_str());
	SendDlgItemMessage(m_Dlg, IDC_METRICS_STATUS, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(statusBuffer));
	return S_OK;
}
