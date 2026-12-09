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
#include "quill/Backend.h"
#ifndef NO_LOGGING
#include "quill/Frontend.h"
#include "quill/LogMacros.h"
#include "quill/Logger.h"
#include "quill/sinks/RotatingFileSink.h"
#include <string_view>
#include <utility>
#endif
#include <mutex>

#include "capture_filter.h"
#include "runtime_aware.h"
#include "version.h"
#include "winreg/WinReg.hpp"

#ifdef _DEBUG
#define MIN_LOG_LEVEL quill::LogLevel::TraceL3
#else
#define MIN_LOG_LEVEL quill::LogLevel::TraceL2
#endif

namespace
{
	std::mutex quillBackendLock;
	uint32_t quillBackendUsers{0};

	std::string to_narrow(const std::wstring& in)
	{
		std::string out;
		out.reserve(in.size());
		for (const auto c : in)
		{
			out.push_back(c < 0x80 ? static_cast<char>(c) : '?');
		}
		return out;
	}
}

void capture_filter::AcquireQuillBackend(const std::string& logPrefix)
{
	std::lock_guard lock{quillBackendLock};
	if (quillBackendUsers++ == 0)
	{
		quill::BackendOptions bopt;
		bopt.thread_name = "QuillBackend_" + logPrefix;
		#ifdef NO_LOGGING
		// only metric samples to process and those are scraped every few seconds at most
		bopt.sleep_duration = std::chrono::milliseconds(50);
		#else
		// sleep briefly when idle, yielding with no sleep keeps a core busy for as long as the filter is loaded and
		// competes with the capture threads; the frontend queues absorb what arrives in the meantime
		bopt.sleep_duration = std::chrono::microseconds(500);
		#endif
		quill::Backend::start(bopt);
	}
}

void capture_filter::ReleaseQuillBackend()
{
	std::lock_guard lock{quillBackendLock};
	if (quillBackendUsers > 0 && --quillBackendUsers == 0)
	{
		quill::Backend::stop();
	}
}

#ifndef NO_LOGGING
namespace
{
	// quill loggers are process wide and shared by name so every filter instance in the process (e.g. one created
	// only to show the property page while another is playing) uses the same loggers, they are created by the first
	// instance and removed by the last
	std::mutex loggingLock;
	int loggingUsers{0};
	int64_t loggingEpochSeconds{0};

	quill::RotatingFileSinkConfig latency_sink_config()
	{
		quill::RotatingFileSinkConfig cfg;
		cfg.set_max_backup_files(3);
		cfg.set_rotation_time_daily("00:00");
		cfg.set_rotation_naming_scheme(quill::RotatingFileSinkConfig::RotationNamingScheme::Date);
		cfg.set_filename_append_option(quill::FilenameAppendOption::None);
		return cfg;
	}

	quill::PatternFormatterOptions latency_pattern()
	{
		return quill::PatternFormatterOptions{"%(time),%(message)", "%H:%M:%S.%Qns", quill::Timezone::GmtTime};
	}
}

void capture_filter::AcquireLogging(const std::string& pLogPrefix)
{
	std::lock_guard lock{loggingLock};
	if (loggingUsers++ == 0)
	{
		loggingEpochSeconds = std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::system_clock::now().time_since_epoch()).count();
		auto filterFileSink = CustomFrontend::create_or_get_sink<quill::RotatingFileSink>(
			(std::filesystem::temp_directory_path() / std::format("{}_{}.log", pLogPrefix, loggingEpochSeconds)).
			string(),
			[]()
			{
				quill::RotatingFileSinkConfig cfg;
				cfg.set_max_backup_files(12);
				cfg.set_rotation_frequency_and_interval('H', 1);
				cfg.set_rotation_naming_scheme(quill::RotatingFileSinkConfig::RotationNamingScheme::DateAndTime);
				cfg.set_filename_append_option(quill::FilenameAppendOption::None);
				return cfg;
			}(),
			quill::FileEventNotifier{});
		auto* logger = CustomFrontend::create_or_get_logger(std::string{filterLoggerName},
		                                                    std::move(filterFileSink),
		                                                    quill::PatternFormatterOptions{
			                                                    "%(time) [%(thread_id)] %(short_source_location:<28) "
			                                                    "LOG_%(log_level:<9) %(logger:<12) %(message)",
			                                                    "%H:%M:%S.%Qns",
			                                                    quill::Timezone::GmtTime
		                                                    });
		auto videoLatencySink = CustomFrontend::create_or_get_sink<quill::RotatingFileSink>(
			(std::filesystem::temp_directory_path() / std::format("{}_video_{}.csv", pLogPrefix,
			                                                     loggingEpochSeconds)).string(),
			latency_sink_config(),
			quill::FileEventNotifier{});
		auto* videoLat = CustomFrontend::create_or_get_logger(std::string{videoLatencyLoggerName},
		                                                      std::move(videoLatencySink), latency_pattern());
		// printing absolutely everything we may ever log
		logger->set_log_level(MIN_LOG_LEVEL);
		videoLat->set_log_level(MIN_LOG_LEVEL);
	}
	mLogData.logger = CustomFrontend::get_logger(std::string{filterLoggerName});
	mLogData.videoLat = CustomFrontend::get_logger(std::string{videoLatencyLoggerName});
	mLogData.audioLat = CustomFrontend::get_logger(std::string{audioLatencyLoggerName});
	mLoggingAcquired = true;
}

void capture_filter::AcquireAudioLatencyLogger(const std::string& pLogPrefix)
{
	std::lock_guard lock{loggingLock};
	mLogData.audioLat = CustomFrontend::get_logger(std::string{audioLatencyLoggerName});
	if (mLogData.audioLat == nullptr)
	{
		auto audioLatencySink = CustomFrontend::create_or_get_sink<quill::RotatingFileSink>(
			(std::filesystem::temp_directory_path() / std::format("{}_audio_{}.csv", pLogPrefix,
			                                                     loggingEpochSeconds)).string(),
			latency_sink_config(),
			quill::FileEventNotifier{});
		mLogData.audioLat = CustomFrontend::create_or_get_logger(std::string{audioLatencyLoggerName},
		                                                         std::move(audioLatencySink), latency_pattern());
		mLogData.audioLat->set_log_level(MIN_LOG_LEVEL);
	}
}

void capture_filter::ReleaseLogging()
{
	std::lock_guard lock{loggingLock};
	if (--loggingUsers > 0)
	{
		return;
	}
	// the removal must complete while the backend is running, a logger still pending removal cannot be recreated
	// so the next filter instance (i.e. the next playback) would throw from its constructor
	for (const auto* name : {filterLoggerName.data(), audioLatencyLoggerName.data(), videoLatencyLoggerName.data()})
	{
		if (auto* logger = CustomFrontend::get_logger(std::string{name}))
		{
			if (quill::Backend::is_running())
			{
				CustomFrontend::remove_logger_blocking(logger);
			}
			else
			{
				CustomFrontend::remove_logger(logger);
			}
		}
	}
}
#endif

capture_filter::capture_filter(LPCTSTR pName, LPUNKNOWN punk, HRESULT* phr, CLSID clsid, const std::string& pLogPrefix,
                               std::wstring pRegKeyBase, uint16_t pDefaultMetricsPort, uint16_t pDefaultWebPort) :
	CSource(pName, punk, clsid),
	mRegKeyBase(ROOT_REG_KEY + std::move(pRegKeyBase)),
	mDefaultWebPort(pDefaultWebPort)
{
	mLogData.prefix = pLogPrefix;
	mMetricsConfig.port = pDefaultMetricsPort;
	mWebConfig.port = pDefaultWebPort;

	#ifndef NO_LOGGING
	AcquireQuillBackend(pLogPrefix);
	mQuillBackendAcquired = true;
	AcquireLogging(pLogPrefix);
	#endif

	auto monitorConfig = mode_switch::GetAllSupportedRefreshRates();
	mRefreshRates = std::move(monitorConfig.refreshRates);
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Initialised filter v{}", mLogData.prefix, EZ_VERSION_STR);
	LOG_INFO(mLogData.logger, "[{}] Monitor {} supported {} ignored {}", mLogData.prefix,
	         monitorConfig.name, monitorConfig.supportedModes, monitorConfig.ignoredModes);
	#endif

	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (auto res = key.TryGetDwordValue(hdrProfileRegKey))
		{
			mHdrProfile = res.GetValue();
		}
		if (auto res = key.TryGetDwordValue(sdrProfileRegKey))
		{
			mSdrProfile = res.GetValue();
		}
		if (auto res = key.TryGetDwordValue(hdrProfileSwitchEnabledRegKey))
		{
			mHdrProfileSwitchEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(refreshRateSwitchEnabledRegKey))
		{
			mRefreshRateSwitchEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(highThreadPriorityEnabledRegKey))
		{
			mHighThreadPriorityEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(audioCaptureEnabledRegKey))
		{
			mAudioCaptureEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(assumeHdrEnabledRegKey))
		{
			mAssumeHdrEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(assumePqEnabledRegKey))
		{
			mAssumePqEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(assumedPeakNitsRegKey))
		{
			if (isValidAssumedPeakNits(res.GetValue()))
			{
				mAssumedPeakNits = res.GetValue();
			}
		}
		if (auto res = key.TryGetDwordValue(metricsEnabledRegKey))
		{
			mMetricsConfig.enabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(metricsPortRegKey))
		{
			if (const auto port = res.GetValue(); port > 0 && port <= 65535)
			{
				mMetricsConfig.port = static_cast<uint16_t>(port);
			}
		}
		if (auto res = key.TryGetStringValue(metricsBindAddressRegKey))
		{
			if (auto addr = to_narrow(res.GetValue()); !addr.empty())
			{
				mMetricsConfig.bindAddress = std::move(addr);
			}
		}
		if (auto res = key.TryGetDwordValue(metricsSignalRetentionRegKey))
		{
			mMetricsConfig.signalRetention = std::chrono::seconds{res.GetValue()};
		}
		if (auto res = key.TryGetDwordValue(webEnabledRegKey))
		{
			mWebConfig.enabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetDwordValue(webPortRegKey))
		{
			if (const auto port = res.GetValue(); port > 0 && port <= 65535)
			{
				mWebConfig.port = static_cast<uint16_t>(port);
			}
		}
		if (auto res = key.TryGetStringValue(webBindAddressRegKey))
		{
			if (auto addr = to_narrow(res.GetValue()); !addr.empty())
			{
				mWebConfig.bindAddress = std::move(addr);
			}
		}
		if (auto res = key.TryGetStringValue(webTokenRegKey))
		{
			mWebConfig.token = to_narrow(res.GetValue());
		}
		if (auto res = key.TryGetStringValue(webNotifyUrlRegKey))
		{
			mWebConfig.notifyUrl = to_narrow(res.GetValue());
		}
		// a value outside a control's range (e.g. edited by hand) is ignored
		auto loadInt = [&key](const wchar_t* regKey, std::string_view control, auto& target)
		{
			if (auto res = key.TryGetDwordValue(regKey))
			{
				const auto* def = find_control(control);
				const auto v = static_cast<int64_t>(res.GetValue());
				if (def != nullptr && v >= def->min && v <= def->max)
				{
					target = static_cast<std::remove_reference_t<decltype(target)>>(v);
				}
			}
		};
		loadInt(patternWidthRegKey, "pattern_width", mPatternConfig.width);
		loadInt(patternHeightRegKey, "pattern_height", mPatternConfig.height);
		loadInt(patternFpsMillihzRegKey, "pattern_fps_millihz", mPatternConfig.fpsMillihz);
		loadInt(patternMaxLuminanceRegKey, "pattern_max_luminance", mPatternConfig.maxLuminance);
		loadInt(patternIdleTimeoutRegKey, "pattern_idle_timeout_s", mPatternIdleTimeoutS);
		loadInt(patternResolvePortRegKey, "pattern_resolve_port", mPatternResolvePort);
		if (auto res = key.TryGetStringValue(patternSignalRegKey))
		{
			if (auto sig = parse_pattern_signal(to_narrow(res.GetValue())))
			{
				mPatternConfig.signal = *sig;
			}
		}
		if (auto res = key.TryGetStringValue(patternRangeRegKey))
		{
			mPatternConfig.fullRange = to_narrow(res.GetValue()) != "limited";
		}
		if (auto res = key.TryGetDwordValue(patternResolveEnabledRegKey))
		{
			mPatternResolveEnabled = res.GetValue() == 1;
		}
		if (auto res = key.TryGetStringValue(patternResolveHostRegKey))
		{
			if (auto host = to_narrow(res.GetValue()); !host.empty())
			{
				mPatternResolveHost = std::move(host);
			}
		}
		#ifndef NO_LOGGING
		LOG_INFO(mLogData.logger,
		         "[{}] Loaded properties from registry [hdrProfile:{}, sdrProfile: {}, profileSwitch: {}, rateSwitch: {}, highPriority: {}, audio: {}, assumeLldv: {}, assumePq: {}, assumedPeakNits: {}]",
		         mLogData.prefix, mHdrProfile, mSdrProfile, mHdrProfileSwitchEnabled, mRefreshRateSwitchEnabled,
		         mHighThreadPriorityEnabled, mAudioCaptureEnabled, mAssumeHdrEnabled.load(), mAssumePqEnabled.load(), mAssumedPeakNits.load());
		#endif

		if (mAudioCaptureEnabled)
		{
			#ifndef NO_LOGGING
			AcquireAudioLatencyLogger(pLogPrefix);
			#endif
		}
	}

	mLoadedSettings.audioCapture = mAudioCaptureEnabled;
	mLoadedSettings.metrics = mMetricsConfig;

	mPattern->SetConfig(mPatternConfig);
	mPattern->SetIdleTimeout(std::chrono::seconds{mPatternIdleTimeoutS});
	mPattern->SetListener([this](const pattern_status& status) { OnPatternStatus(status); });

	if (mMetricsConfig.enabled)
	{
		if (!mQuillBackendAcquired)
		{
			AcquireQuillBackend(pLogPrefix);
			mQuillBackendAcquired = true;
		}
		if (auto err = mMetrics.start(pLogPrefix, mMetricsConfig); err.empty())
		{
			mMetricsStatus = "Serving " + mMetrics.endpoint();
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Prometheus metrics available at {}", mLogData.prefix, mMetrics.endpoint());
			#endif
		}
		else
		{
			mMetricsStatus = err;
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Prometheus metrics are unavailable: {}", mLogData.prefix, err);
			#else
			ReleaseQuillBackend();
			mQuillBackendAcquired = false;
			#endif
		}
	}
}

capture_filter::~capture_filter()
{
	StopWebApi();
	#ifndef NO_LOGGING
	if (mLoggingAcquired)
	{
		LOG_INFO(mLogData.logger, "[{}] Stopping metrics", mLogData.prefix);
	}
	#endif
	mMetrics.stop();
	// delete the pins here rather than in ~CSource so anything they log as they are torn down happens before the
	// loggers are released
	ReleasePinsAndClock();
	#ifndef NO_LOGGING
	if (mLoggingAcquired)
	{
		LOG_INFO(mLogData.logger, "[{}] Shutting down logging system", mLogData.prefix);
		ReleaseLogging();
	}
	#endif
	if (mQuillBackendAcquired)
	{
		ReleaseQuillBackend();
	}
}

void capture_filter::ReleasePinsAndClock()
{
	#ifndef NO_LOGGING
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [t0] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
	#endif
	// the pin destructor removes it from m_paStreams and decrements m_iPins
	while (m_iPins > 0)
	{
		#ifndef NO_LOGGING
		LOG_INFO(mLogData.logger, "[{}] Deleting pin {} at {:.1f}ms", mLogData.prefix, m_iPins - 1, elapsed());
		#endif
		delete m_paStreams[m_iPins - 1];
	}
	// the clock is never handed out (QueryInterface returns the filter itself) so the filter holds the only
	// reference, releasing it deletes the clock and stops its advise thread
	if (mClock)
	{
		#ifndef NO_LOGGING
		LOG_INFO(mLogData.logger, "[{}] Releasing clock at {:.1f}ms", mLogData.prefix, elapsed());
		#endif
		mClock->Release();
		mClock = nullptr;
	}
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Pins and clock released at {:.1f}ms", mLogData.prefix, elapsed());
	#endif
}

STDMETHODIMP capture_filter::NonDelegatingQueryInterface(REFIID riid, void** ppv)
{
	CheckPointer(ppv, E_POINTER)

	if (riid == _uuidof(IReferenceClock))
	{
		return GetInterface(static_cast<IReferenceClock*>(this), ppv);
	}
	if (riid == _uuidof(IAMFilterMiscFlags))
	{
		return GetInterface(static_cast<IAMFilterMiscFlags*>(this), ppv);
	}
	if (riid == _uuidof(ISpecifyPropertyPages2))
	{
		return GetInterface(static_cast<ISpecifyPropertyPages2*>(this), ppv);
	}
	if (riid == IID_ISpecifyPropertyPages)
	{
		return GetInterface(static_cast<ISpecifyPropertyPages*>(this), ppv);
	}
	if (riid == IID_ISignalInfo)
	{
		return GetInterface(static_cast<ISignalInfo*>(this), ppv);
	}
	return CSource::NonDelegatingQueryInterface(riid, ppv);
}

void capture_filter::GetReferenceTime(REFERENCE_TIME* rt) const
{
	m_pClock->GetTime(rt);
}

HRESULT capture_filter::GetTime(REFERENCE_TIME* pTime)
{
	return mClock->GetTime(pTime);
}

HRESULT capture_filter::AdviseTime(REFERENCE_TIME baseTime, REFERENCE_TIME streamTime, HEVENT hEvent,
                                   DWORD_PTR* pdwAdviseCookie)
{
	return mClock->AdviseTime(baseTime, streamTime, hEvent, pdwAdviseCookie);
}

HRESULT capture_filter::AdvisePeriodic(REFERENCE_TIME startTime, REFERENCE_TIME periodTime,
                                       HSEMAPHORE hSemaphore, DWORD_PTR* pdwAdviseCookie)
{
	return mClock->AdvisePeriodic(startTime, periodTime, hSemaphore, pdwAdviseCookie);
}

HRESULT capture_filter::Unadvise(DWORD_PTR dwAdviseCookie)
{
	return mClock->Unadvise(dwAdviseCookie);
}

ULONG capture_filter::GetMiscFlags()
{
	return AM_FILTER_MISC_FLAGS_IS_SOURCE;
};

STDMETHODIMP capture_filter::GetState(DWORD dw, FILTER_STATE* pState)
{
	CBaseFilter::GetState(dw, pState);
	return *pState == State_Paused ? VFW_S_CANT_CUE : S_OK;
}

STDMETHODIMP capture_filter::SetSyncSource(IReferenceClock* pClock)
{
	CBaseFilter::SetSyncSource(pClock);
	for (auto i = 0; i < m_iPins; i++)
	{
		auto stream = dynamic_cast<CBaseStreamControl*>(m_paStreams[i]);
		if (stream != nullptr)
			stream->SetSyncSource(pClock);
		else
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] pin {} is not a CBaseStreamControl!", mLogData.prefix, i);
			#endif
		}
	}
	return NOERROR;
}

HRESULT capture_filter::JoinFilterGraph(IFilterGraph* pGraph, LPCWSTR pName)
{
	auto hr = CSource::JoinFilterGraph(pGraph, pName);
	if (SUCCEEDED(hr))
	{
		for (auto i = 0; i < m_iPins; i++)
		{
			auto stream = dynamic_cast<CBaseStreamControl*>(m_paStreams[i]);
			stream->SetFilterGraph(m_pSink);
		}
	}
	return hr;
}

STDMETHODIMP capture_filter::Run(REFERENCE_TIME tStart)
{
	int64_t rt;
	GetReferenceTime(&rt);
	int64_t hrt = high_res_now();

	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Filter has started running at {} / {}", mLogData.prefix, rt, hrt);
	#endif

	for (auto i = 0; i < m_iPins; i++)
	{
		auto stream = dynamic_cast<runtime_aware*>(m_paStreams[i]);
		stream->SetStartTime(rt, hrt);
		const auto s1 = dynamic_cast<CBaseStreamControl*>(m_paStreams[i]);
		s1->NotifyFilterState(State_Running, tStart);
	}
	if (mWeb)
	{
		mWeb->snapshot.SetRunState(filter_run_state::RUNNING);
	}
	{
		std::lock_guard lock{mSettingsLock};
		mStreaming = true;
		UpdateResolveClient();
	}
	return CBaseFilter::Run(tStart);
}

STDMETHODIMP capture_filter::Pause()
{
	for (auto i = 0; i < m_iPins; i++)
	{
		const auto s1 = dynamic_cast<CBaseStreamControl*>(m_paStreams[i]);
		s1->NotifyFilterState(State_Paused);
	}
	if (mWeb)
	{
		mWeb->snapshot.SetRunState(filter_run_state::PAUSED);
	}
	{
		std::lock_guard lock{mSettingsLock};
		mStreaming = true;
		UpdateResolveClient();
	}
	return CBaseFilter::Pause();
}

STDMETHODIMP capture_filter::Stop()
{
	REFERENCE_TIME rt;
	GetReferenceTime(&rt);

	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Filter has stopped running at {}", mLogData.prefix, rt);
	#endif

	{
		// nothing can show a pattern while stopped, so the Resolve client disconnects (ending a session it started);
		// an HTTP session is kept, playing again resumes it
		std::lock_guard lock{mSettingsLock};
		mStreaming = false;
		UpdateResolveClient();
	}

	for (auto i = 0; i < m_iPins; i++)
	{
		auto stream = dynamic_cast<runtime_aware*>(m_paStreams[i]);
		stream->SetStopTime(rt);
		auto s1 = dynamic_cast<CBaseStreamControl*>(m_paStreams[i]);
		s1->NotifyFilterState(State_Stopped);
	}
	const auto hr = CBaseFilter::Stop();
	{
		// an open property page holds the filter and its modal frame disables the host's window; a host that kills
		// the frame's thread when playback stops (JRiver does after 2s) leaves its window disabled and the filter
		// alive, so ask the page to close itself now
		std::lock_guard infoCallbackLock{mInfoCallbackLock};
		for (auto* cb : InfoCallbacks())
		{
			cb->OnFilterStopped();
		}
	}
	return hr;
}

HRESULT capture_filter::SetHDRProfile(DWORD profile)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(hdrProfileRegKey, profile))
		{
			if (res)
			{
				mHdrProfile = profile;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetSDRProfile(DWORD profile)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(sdrProfileRegKey, profile))
		{
			if (res)
			{
				mSdrProfile = profile;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetHdrProfileSwitchEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(hdrProfileSwitchEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				mHdrProfileSwitchEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetRefreshRateSwitchEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(refreshRateSwitchEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				mRefreshRateSwitchEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetHighThreadPriorityEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(highThreadPriorityEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				mHighThreadPriorityEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetAudioCaptureEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(audioCaptureEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				mAudioCaptureEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetAssumeHdrEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(assumeHdrEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				// applies from the next frame
				mAssumeHdrEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetAssumePqEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(assumePqEnabledRegKey, enabled ? 1 : 0))
		{
			if (res)
			{
				// applies from the next frame
				mAssumePqEnabled = enabled;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetAssumedPeakNits(DWORD nits)
{
	if (!isValidAssumedPeakNits(nits))
	{
		return E_INVALIDARG;
	}
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(assumedPeakNitsRegKey, nits))
		{
			if (res)
			{
				// applies from the next frame
				mAssumedPeakNits = nits;
				return S_OK;
			}
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetMetricsEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(metricsEnabledRegKey, enabled ? 1 : 0))
		{
			if (mMetricsConfig.enabled != enabled)
			{
				mMetricsConfig.enabled = enabled;
				mMetricsStatus = "Applies when the filter is next loaded";
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetMetricsPort(DWORD port)
{
	std::lock_guard lock{mSettingsLock};
	if (port == 0 || port > 65535)
	{
		return E_INVALIDARG;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(metricsPortRegKey, port))
		{
			if (mMetricsConfig.port != port)
			{
				mMetricsConfig.port = static_cast<uint16_t>(port);
				mMetricsStatus = "Applies when the filter is next loaded";
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetMetricsBindAddress(const std::wstring& address)
{
	std::lock_guard lock{mSettingsLock};
	if (address.empty())
	{
		return E_INVALIDARG;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetStringValue(metricsBindAddressRegKey, address))
		{
			if (auto narrow = to_narrow(address); mMetricsConfig.bindAddress != narrow)
			{
				mMetricsConfig.bindAddress = std::move(narrow);
				mMetricsStatus = "Applies when the filter is next loaded";
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

namespace
{
	// the address a browser on another PC would use to reach a server bound to bindAddress
	std::string web_host(const std::string& bindAddress)
	{
		if (bindAddress == "0.0.0.0" || bindAddress == "::" || bindAddress == "[::]")
		{
			char name[256]{};
			DWORD size = sizeof(name);
			if (GetComputerNameExA(ComputerNameDnsHostname, name, &size) && size > 0)
			{
				return std::string{name, size};
			}
			return "localhost";
		}
		if (bindAddress.find(':') != std::string::npos && !bindAddress.starts_with('['))
		{
			return "[" + bindAddress + "]";
		}
		return bindAddress;
	}

	constexpr auto webPendingStatus = "Applies when the filter is next loaded";
}

void capture_filter::StartWebApi()
{
	if (!mWebConfig.enabled || mWeb)
	{
		return;
	}
	if (mWebConfig.token.empty())
	{
		// enabled by editing the registry, the page always makes one when it is enabled there
		NewWebToken();
	}
	mWeb = std::make_unique<web_adapter>(this);
	// sends the snapshot everything so it is complete before the first request
	SetStatusCallback(&mWeb->snapshot);

	std::string error;
	mWebServer = web_server::Acquire(mWebConfig.bindAddress, mWebConfig.port, EZ_VERSION_STR, error);
	if (!mWebServer)
	{
		mWebStatus = error;
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] Web API is unavailable: {}", mLogData.prefix, error);
		#endif
		SetStatusCallback(nullptr);
		mWeb.reset();
		return;
	}
	mWebRegistration = mWebServer->Api().Register(mWeb.get(), GetWebId(), GetWebName(), mWebConfig.token);
	mWebUrl = std::format("http://{}:{}/#t={}", web_host(mWebConfig.bindAddress), mWebConfig.port,
	                      mWebConfig.token);
	mWebStatus = std::format("Serving {} as {}", mWebServer->Url(), mWebRegistration->id);
	if (!web_api::IsLoopbackAddress(mWebConfig.bindAddress) && mWebConfig.port != mDefaultWebPort)
	{
		mWebStatus += std::format(", port {} is not covered by the installed firewall rule", mWebConfig.port);
	}
	if (!mWebConfig.notifyUrl.empty())
	{
		auto notifier = std::make_unique<web_notifier>(mWebRegistration->id, mWebRegistration->name);
		if (auto err = notifier->Start(mWebConfig.notifyUrl); err.empty())
		{
			mWebNotifier = std::move(notifier);
			// sends the current summary straight away, so Home Assistant knows the filter is loaded
			mWeb->snapshot.SetSummaryListener([n = mWebNotifier.get()](const status_summary& s, filter_run_state st)
			{
				n->Notify(notify_event{s, st});
			});
		}
		else
		{
			mWebStatus += "; " + err;
		}
	}
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Web API {}", mLogData.prefix, mWebStatus);
	#endif
}

void capture_filter::StopWebApi()
{
	// called at the start of teardown, so the Resolve client and any request waiting for a pattern finish first
	ShutdownPatternGenerator();
	if (mWebNotifier)
	{
		// waits for a listener call in progress, then aborts a send in progress
		mWeb->snapshot.SetSummaryListener(nullptr);
		mWebNotifier.reset();
	}
	if (mWebServer)
	{
		// waits for a request in progress, none can start once this returns
		mWebServer->Api().Unregister(mWebRegistration);
		mWebRegistration.reset();
		mWebServer.reset();
	}
	if (mWeb)
	{
		SetStatusCallback(nullptr);
		mWeb.reset();
	}
}

void capture_filter::NotifyControls(bool includePage)
{
	std::lock_guard settingsLock{mSettingsLock};
	bool pending = false;
	for (const auto& def : web_controls())
	{
		pending |= WebControlPending(def);
	}
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	for (auto* cb : InfoCallbacks())
	{
		if (cb == mInfoCallback && !includePage)
		{
			continue;
		}
		cb->ReloadControls(mRefreshRateSwitchEnabled, mHdrProfileSwitchEnabled, mHdrProfile, mSdrProfile,
		                   mHighThreadPriorityEnabled, mAudioCaptureEnabled);
		cb->ReloadMetricsControls(mMetricsConfig.enabled, mMetricsConfig.bindAddress, mMetricsConfig.port,
		                          mMetricsStatus);
		cb->ReloadWebControls(mWebConfig.enabled, mWebConfig.bindAddress, mWebConfig.port, mWebConfig.notifyUrl,
		                      WebStatus(), mWebUrl, mWebConfig.token);
	}
	if (mWeb)
	{
		mWeb->snapshot.SetPendingReload(pending);
	}
}

control_value capture_filter::GetWebControl(const control_def& def) const
{
	std::lock_guard lock{mSettingsLock};
	const auto& n = def.name;
	if (n == "refresh_rate_switch") return mRefreshRateSwitchEnabled;
	if (n == "hdr_profile_switch") return mHdrProfileSwitchEnabled;
	if (n == "hdr_profile") return static_cast<int64_t>(mHdrProfile);
	if (n == "sdr_profile") return static_cast<int64_t>(mSdrProfile);
	if (n == "high_thread_priority") return mHighThreadPriorityEnabled;
	if (n == "audio_capture") return mAudioCaptureEnabled;
	if (n == "metrics_enabled") return mMetricsConfig.enabled;
	if (n == "metrics_port") return static_cast<int64_t>(mMetricsConfig.port);
	if (n == "metrics_bind_address") return mMetricsConfig.bindAddress;
	if (n == "pattern_width") return static_cast<int64_t>(mPatternConfig.width);
	if (n == "pattern_height") return static_cast<int64_t>(mPatternConfig.height);
	if (n == "pattern_fps_millihz") return static_cast<int64_t>(mPatternConfig.fpsMillihz);
	if (n == "pattern_signal") return std::string{to_string(mPatternConfig.signal)};
	if (n == "pattern_range") return std::string{mPatternConfig.fullRange ? "full" : "limited"};
	if (n == "pattern_max_luminance") return static_cast<int64_t>(mPatternConfig.maxLuminance);
	if (n == "pattern_idle_timeout_s") return static_cast<int64_t>(mPatternIdleTimeoutS);
	if (n == "pattern_resolve_enabled") return mPatternResolveEnabled;
	if (n == "pattern_resolve_host") return mPatternResolveHost;
	if (n == "pattern_resolve_port") return static_cast<int64_t>(mPatternResolvePort);
	return false;
}

bool capture_filter::SetWebControl(const control_def& def, const control_value& value)
{
	std::lock_guard lock{mSettingsLock};
	const auto& n = def.name;
	HRESULT hr = E_INVALIDARG;
	if (n.starts_with("pattern_"))
	{
		hr = SetPatternControl(def, value);
	}
	else if (const auto* b = std::get_if<bool>(&value))
	{
		if (n == "refresh_rate_switch") hr = SetRefreshRateSwitchEnabled(*b);
		else if (n == "hdr_profile_switch") hr = SetHdrProfileSwitchEnabled(*b);
		else if (n == "high_thread_priority") hr = SetHighThreadPriorityEnabled(*b);
		else if (n == "audio_capture") hr = SetAudioCaptureEnabled(*b);
		else if (n == "metrics_enabled") hr = SetMetricsEnabled(*b);
	}
	else if (const auto* i = std::get_if<int64_t>(&value))
	{
		const auto dw = static_cast<DWORD>(*i);
		if (n == "hdr_profile") hr = SetHDRProfile(dw);
		else if (n == "sdr_profile") hr = SetSDRProfile(dw);
		else if (n == "metrics_port") hr = SetMetricsPort(dw);
	}
	else if (const auto* str = std::get_if<std::string>(&value))
	{
		if (n == "metrics_bind_address") hr = SetMetricsBindAddress(std::wstring{str->begin(), str->end()});
	}
	if (hr != S_OK)
	{
		return false;
	}
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Web API set {}", mLogData.prefix, n);
	#endif
	NotifyControls(true);
	return true;
}

HRESULT capture_filter::SetPatternControl(const control_def& def, const control_value& value)
{
	winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase};
	if (!key)
	{
		return E_FAIL;
	}
	const auto& n = def.name;
	bool resolveChanged = false;
	if (const auto* i = std::get_if<int64_t>(&value))
	{
		const auto dw = static_cast<DWORD>(*i);
		const wchar_t* regKey = nullptr;
		if (n == "pattern_width") regKey = patternWidthRegKey;
		else if (n == "pattern_height") regKey = patternHeightRegKey;
		else if (n == "pattern_fps_millihz") regKey = patternFpsMillihzRegKey;
		else if (n == "pattern_max_luminance") regKey = patternMaxLuminanceRegKey;
		else if (n == "pattern_idle_timeout_s") regKey = patternIdleTimeoutRegKey;
		else if (n == "pattern_resolve_port") regKey = patternResolvePortRegKey;
		if (regKey == nullptr)
		{
			return E_INVALIDARG;
		}
		if (!key.TrySetDwordValue(regKey, dw))
		{
			return E_FAIL;
		}
		if (n == "pattern_width") mPatternConfig.width = static_cast<int>(dw);
		else if (n == "pattern_height") mPatternConfig.height = static_cast<int>(dw);
		else if (n == "pattern_fps_millihz") mPatternConfig.fpsMillihz = static_cast<int>(dw);
		else if (n == "pattern_max_luminance") mPatternConfig.maxLuminance = static_cast<int>(dw);
		else if (n == "pattern_idle_timeout_s")
		{
			mPatternIdleTimeoutS = dw;
			mPattern->SetIdleTimeout(std::chrono::seconds{dw});
		}
		else
		{
			resolveChanged = mPatternResolvePort != dw;
			mPatternResolvePort = static_cast<uint16_t>(dw);
		}
	}
	else if (const auto* b = std::get_if<bool>(&value))
	{
		if (n != "pattern_resolve_enabled")
		{
			return E_INVALIDARG;
		}
		if (!key.TrySetDwordValue(patternResolveEnabledRegKey, *b ? 1 : 0))
		{
			return E_FAIL;
		}
		resolveChanged = mPatternResolveEnabled != *b;
		mPatternResolveEnabled = *b;
	}
	else if (const auto* str = std::get_if<std::string>(&value))
	{
		const std::wstring wide{str->begin(), str->end()};
		if (n == "pattern_signal")
		{
			const auto sig = parse_pattern_signal(*str);
			if (!sig || !key.TrySetStringValue(patternSignalRegKey, wide))
			{
				return sig ? E_FAIL : E_INVALIDARG;
			}
			mPatternConfig.signal = *sig;
		}
		else if (n == "pattern_range")
		{
			if (!key.TrySetStringValue(patternRangeRegKey, wide))
			{
				return E_FAIL;
			}
			mPatternConfig.fullRange = *str != "limited";
		}
		else if (n == "pattern_resolve_host")
		{
			if (!key.TrySetStringValue(patternResolveHostRegKey, wide))
			{
				return E_FAIL;
			}
			resolveChanged = mPatternResolveHost != *str;
			mPatternResolveHost = *str;
		}
		else
		{
			return E_INVALIDARG;
		}
	}
	// a running session picks up a new format on its next frame
	mPattern->SetConfig(mPatternConfig);
	if (resolveChanged)
	{
		UpdateResolveClient();
	}
	return S_OK;
}

void capture_filter::UpdateResolveClient()
{
	if (mPatternResolveEnabled && mStreaming)
	{
		if (!mResolveClient)
		{
			mResolveClient = std::make_unique<resolve_client>(*mPattern, [this](const std::string& msg)
			{
				#ifndef NO_LOGGING
				LOG_INFO(mLogData.logger, "[{}] {}", mLogData.prefix, msg);
				#endif
			});
		}
		mResolveClient->Start(mPatternResolveHost, mPatternResolvePort);
	}
	else if (mResolveClient)
	{
		mResolveClient->Stop();
	}
}

void capture_filter::OnPatternStatus(const pattern_status& status)
{
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	#ifndef NO_LOGGING
	if (status.active != mPatternStatus.active || status.source != mPatternStatus.source)
	{
		LOG_INFO(mLogData.logger, "[{}] Pattern mode {} ({})", mLogData.prefix, status.active ? "on" : "off",
		         to_string(status.active ? status.source : mPatternStatus.source));
	}
	if (!status.error.empty() && status.error != mPatternStatus.error)
	{
		LOG_ERROR(mLogData.logger, "[{}] Pattern mode ended: {}", mLogData.prefix, status.error);
	}
	#endif
	mPatternStatus = status;
	for (auto* cb : InfoCallbacks())
	{
		cb->ReloadPattern(&mPatternStatus);
	}
}

void capture_filter::ShutdownPatternGenerator()
{
	std::unique_ptr<resolve_client> client;
	{
		std::lock_guard lock{mSettingsLock};
		client = std::move(mResolveClient);
	}
	// joins its thread, which may be calling back into the filter so must not hold the settings lock
	client.reset();
	mPattern->Shutdown();
}

bool capture_filter::WebControlPending(const control_def& def) const
{
	std::lock_guard lock{mSettingsLock};
	const auto& n = def.name;
	if (n == "audio_capture") return mAudioCaptureEnabled != mLoadedSettings.audioCapture;
	if (n == "metrics_enabled") return mMetricsConfig.enabled != mLoadedSettings.metrics.enabled;
	if (n == "metrics_port") return mMetricsConfig.port != mLoadedSettings.metrics.port;
	if (n == "metrics_bind_address") return mMetricsConfig.bindAddress != mLoadedSettings.metrics.bindAddress;
	return false;
}

HRESULT capture_filter::SetWebEnabled(bool enabled)
{
	std::lock_guard lock{mSettingsLock};
	if (enabled && mWebConfig.token.empty() && FAILED(NewWebToken()))
	{
		return E_FAIL;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(webEnabledRegKey, enabled ? 1 : 0))
		{
			if (mWebConfig.enabled != enabled)
			{
				mWebConfig.enabled = enabled;
				mWebStatus = webPendingStatus;
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetWebPort(DWORD port)
{
	std::lock_guard lock{mSettingsLock};
	if (port == 0 || port > 65535)
	{
		return E_INVALIDARG;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetDwordValue(webPortRegKey, port))
		{
			if (mWebConfig.port != port)
			{
				mWebConfig.port = static_cast<uint16_t>(port);
				mWebStatus = webPendingStatus;
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetWebBindAddress(const std::wstring& address)
{
	std::lock_guard lock{mSettingsLock};
	if (address.empty())
	{
		return E_INVALIDARG;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetStringValue(webBindAddressRegKey, address))
		{
			if (auto narrow = to_narrow(address); mWebConfig.bindAddress != narrow)
			{
				mWebConfig.bindAddress = std::move(narrow);
				mWebStatus = webPendingStatus;
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::SetWebNotifyUrl(const std::wstring& url)
{
	std::lock_guard lock{mSettingsLock};
	if (!url.empty() && !url.starts_with(L"http://") && !url.starts_with(L"https://"))
	{
		return E_INVALIDARG;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetStringValue(webNotifyUrlRegKey, url))
		{
			if (auto narrow = to_narrow(url); mWebConfig.notifyUrl != narrow)
			{
				mWebConfig.notifyUrl = std::move(narrow);
				mWebStatus = webPendingStatus;
			}
			return S_OK;
		}
	}
	return E_FAIL;
}

HRESULT capture_filter::NewWebToken()
{
	std::lock_guard lock{mSettingsLock};
	auto token = web_server::NewToken();
	if (token.empty())
	{
		return E_FAIL;
	}
	if (winreg::RegKey key{HKEY_CURRENT_USER, mRegKeyBase})
	{
		if (const auto res = key.TrySetStringValue(webTokenRegKey, std::wstring{token.begin(), token.end()}))
		{
			mWebConfig.token = std::move(token);
			if (mWebServer)
			{
				// a running server keeps the token it started with
				mWebStatus = webPendingStatus;
			}
			mWebUrl = std::format("http://{}:{}/#t={}", web_host(mWebConfig.bindAddress), mWebConfig.port,
			                      mWebConfig.token);
			return S_OK;
		}
	}
	return E_FAIL;
}

STDMETHODIMP capture_filter::GetPages(CAUUID* pPages)
{
	CheckPointer(pPages, E_POINTER)
	pPages->cElems = 1;
	pPages->pElems = static_cast<GUID*>(CoTaskMemAlloc(sizeof(GUID) * pPages->cElems));
	if (pPages->pElems == nullptr)
	{
		return E_OUTOFMEMORY;
	}
	pPages->pElems[0] = GetPropertyPageClsid();
	return S_OK;
}

STDMETHODIMP capture_filter::CreatePage(const GUID& guid, IPropertyPage** ppPage)
{
	CheckPointer(ppPage, E_POINTER)
	HRESULT hr = S_OK;

	if (*ppPage != nullptr)
	{
		return E_INVALIDARG;
	}

	if (guid == GetPropertyPageClsid())
	{
		*ppPage = new CSignalInfoProp(nullptr, &hr);
	}

	if (SUCCEEDED(hr) && *ppPage)
	{
		(*ppPage)->AddRef();
		return S_OK;
	}
	delete*ppPage;
	ppPage = nullptr;
	return E_FAIL;
}

void capture_filter::OnModeUpdated(const mode_switch_result& result)
{
	switch (result.request)
	{
	case REFRESH_RATE:
		mDisplayStatus.status = result.rateSwitch.displayStatus;
		mDisplayStatus.freq = result.rateSwitch.refreshRate;
		break;
	case MC_PROFILE:
		break;
	}

	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mDisplayStatus);
	}
}

void capture_filter::OnVideoFormatLoaded(video_format* vf)
{
	mVideoOutputStatus.outX = vf->cx;
	mVideoOutputStatus.outY = vf->cy;
	mVideoOutputStatus.outAspectX = vf->aspectX;
	mVideoOutputStatus.outAspectY = vf->aspectY;
	mVideoOutputStatus.outFps = vf->fps;

	switch (vf->colourFormat)
	{
	case COLOUR_FORMAT_UNKNOWN:
		mVideoOutputStatus.outColourFormat = "?";
		break;
	case RGB:
		mVideoOutputStatus.outColourFormat = "RGB";
		break;
	case REC601:
		mVideoOutputStatus.outColourFormat = "REC601";
		break;
	case REC709:
		mVideoOutputStatus.outColourFormat = "REC709";
		break;
	case BT2020:
		mVideoOutputStatus.outColourFormat = "BT2020";
		break;
	case BT2020C:
		mVideoOutputStatus.outColourFormat = "BT2020C";
		break;
	case P3D65:
		mVideoOutputStatus.outColourFormat = "P3D65";
		break;
	}

	switch (vf->quantisation)
	{
	case QUANTISATION_UNKNOWN:
		mVideoOutputStatus.outQuantisation = "?";
		break;
	case QUANTISATION_LIMITED:
		mVideoOutputStatus.outQuantisation = "Limited";
		break;
	case QUANTISATION_FULL:
		mVideoOutputStatus.outQuantisation = "Full";
		break;
	}

	switch (vf->saturation)
	{
	case SATURATION_UNKNOWN:
		mVideoOutputStatus.outSaturation = "?";
		break;
	case SATURATION_LIMITED:
		mVideoOutputStatus.outSaturation = "Limited";
		break;
	case SATURATION_FULL:
		mVideoOutputStatus.outSaturation = "Full";
		break;
	case EXTENDED_GAMUT:
		mVideoOutputStatus.outSaturation = "Extended";
		break;
	}

	mVideoOutputStatus.outBitDepth = vf->pixelFormat.bitDepth;

	switch (vf->pixelFormat.subsampling)
	{
	case YUV_420:
		mVideoOutputStatus.outSubsampling = "YUV 4:2:0";
		break;
	case YUV_422:
		mVideoOutputStatus.outSubsampling = "YUV 4:2:2";
		break;
	case YUV_444:
		mVideoOutputStatus.outSubsampling = "YUV 4:4:4";
		break;
	case RGB_444:
		mVideoOutputStatus.outSubsampling = "RGB 4:4:4";
		break;
	}

	mVideoOutputStatus.outPixelStructure = vf->pixelFormat.name;
	switch (vf->hdrMeta.transferFunction)
	{
	case 4:
		mVideoOutputStatus.outTransferFunction = "REC.709";
		break;
	case 15:
		mVideoOutputStatus.outTransferFunction = "SMPTE ST 2084 (PQ)";
		break;
	case 16:
		mVideoOutputStatus.outTransferFunction = "HLG";
		break;
	default:
		mVideoOutputStatus.outTransferFunction = "?";
		break;
	}

	PublishVideoSignalMetrics();

	// what crosses the bus is the captured format, the DV tunnel is captured as RGB and decoded to P210 on the CPU
	const auto& busFormat = vf->dvTunnel ? vf->dvCaptureFormat : vf->pixelFormat;
	mDeviceStatus.bandwidthUsed = captureBytesPerSecond(busFormat, vf->cx, vf->cy, vf->fps);
	#ifndef NO_LOGGING
	if (mDeviceStatus.bandwidth > 0.0 && mDeviceStatus.bandwidthUsed > mDeviceStatus.bandwidth)
	{
		LOG_WARNING(mLogData.logger,
		            "[{}] Capturing {}x{}@{:.3f} {} needs {:.0f}MB/s, more than the estimated {:.0f}MB/s available, expect dropped frames",
		            mLogData.prefix, vf->cx, vf->cy, vf->fps, busFormat.name,
		            mDeviceStatus.bandwidthUsed / 1e6, mDeviceStatus.bandwidth / 1e6);
	}
	#endif

	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mVideoOutputStatus);
		cb->Reload(&mDeviceStatus);
	}
}

void capture_filter::OnHdrUpdated(MediaSideDataHDR* hdr, MediaSideDataHDRContentLightLevel* light)
{
	if (hdr == nullptr)
	{
		mHdrStatus.hdrOn = false;
	}
	else
	{
		mHdrStatus.hdrOn = true;
		mHdrStatus.hdrPrimaryRX = hdr->display_primaries_x[2];
		mHdrStatus.hdrPrimaryRY = hdr->display_primaries_y[2];
		mHdrStatus.hdrPrimaryGX = hdr->display_primaries_x[0];
		mHdrStatus.hdrPrimaryGY = hdr->display_primaries_y[0];
		mHdrStatus.hdrPrimaryBX = hdr->display_primaries_x[1];
		mHdrStatus.hdrPrimaryBY = hdr->display_primaries_y[1];
		mHdrStatus.hdrWpX = hdr->white_point_x;
		mHdrStatus.hdrWpY = hdr->white_point_y;
		mHdrStatus.hdrMinDML = hdr->min_display_mastering_luminance;
		mHdrStatus.hdrMaxDML = hdr->max_display_mastering_luminance;
		mHdrStatus.hdrMaxCLL = light->MaxCLL;
		mHdrStatus.hdrMaxFALL = light->MaxFALL;
	}

	PublishVideoSignalMetrics();

	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mHdrStatus);
	}
}

void capture_filter::OnAudioFormatLoaded(audio_format* af)
{
	mAudioOutputStatus.audioOutChannelLayout = af->channelLayout;
	mAudioOutputStatus.audioOutBitDepth = af->bitDepth;
	mAudioOutputStatus.audioOutCodec = codecNames[af->codec];
	mAudioOutputStatus.audioOutFs = af->fs;
	constexpr double epsilon = 1e-6;
	mAudioOutputStatus.audioOutLfeOffset = std::abs(af->lfeLevelAdjustment - unity) <= epsilon * std::abs(
		                                       af->lfeLevelAdjustment)
		                                       ? 0
		                                       : -10;
	if (af->lfeChannelIndex == not_present)
	{
		mAudioOutputStatus.audioOutLfeChannelIndex = -1;
	}
	else
	{
		mAudioOutputStatus.audioOutLfeChannelIndex = af->lfeChannelIndex + af->channelOffsets[af->lfeChannelIndex];
	}
	mAudioOutputStatus.audioOutChannelCount = af->outputChannelCount;
	mAudioOutputStatus.audioOutDataBurstSize = af->dataBurstSize;

	PublishAudioSignalMetrics();

	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mAudioOutputStatus);
	}
}
