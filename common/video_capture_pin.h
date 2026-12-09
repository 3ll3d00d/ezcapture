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
#ifndef VIDEO_CAPTURE_PIN_HEADER
#define VIDEO_CAPTURE_PIN_HEADER

#define NOMINMAX // quill does not compile without this

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#define S_RECONNECTION_UNNECESSARY ((HRESULT)1024L)

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

#include "capture_pin.h"
#include "modeswitcher.h"
#include "lavfilters_side_data.h"
#include "bgr10_rgb48.h"
#include "r210_rgb48.h"
#include "uyvy_yv16.h"
#include "v210_p210.h"
#include "y210_p210.h"
#include "yuv2_yv16.h"
#include "yuy2_yv16.h"
#include "pattern_renderer.h"

#include <algorithm>
#include <format>
#include <numeric>
#include <vector>

/**
 * A stream of video flowing from the capture device to an output pin.
 */
class video_capture_pin : public capture_pin
{
public:
	STDMETHODIMP SetFormat(AM_MEDIA_TYPE* pmt) override
	{
		#ifndef NO_LOGGING
		logVideoMediaType(mLogData, "VideoCapturePin::SetFormat", pmt);
		#endif

		return VFW_E_INVALIDMEDIATYPE;
	}

	HRESULT SetMediaType(const CMediaType* pmt) override
	{
		#ifndef NO_LOGGING
		logVideoMediaType(mLogData, "VideoCapturePin::SetMediaType", pmt);
		#endif

		return capture_pin::SetMediaType(pmt);
	}

	HRESULT CheckMediaType(const CMediaType* pmt) override
	{
		#ifndef NO_LOGGING
		logVideoMediaType(mLogData, "VideoCapturePin::CheckMediaType", pmt);
		#endif

		CAutoLock lock(m_pFilter->pStateLock());

		auto hr = E_FAIL;
		auto idx = 0;
		CMediaType mt;
		if (S_OK == GetMediaType(idx++, &mt))
		{
			if (mt == *pmt)
			{
				hr = S_OK;
			}
			else if (S_OK == GetMediaType(idx, &mt))
			{
				if (mt == *pmt)
				{
					hr = S_OK;
				}
			}
		}

		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] CapturePin::CheckMediaType (idx: {}, res: {:#08x}, sz: {})",
		             mLogData.prefix, idx, static_cast<unsigned long>(hr), pmt->GetSampleSize());
		#endif

		return hr;
	}

protected:
	video_capture_pin(HRESULT* phr, CSource* pParent, LPCSTR pObjectName, LPCWSTR pPinName, std::string pLogPrefix,
	                  const video_format& pVideoFormat, pixel_format_fallbacks pFallbacks, device_type pType) :
		capture_pin(phr, pParent, pObjectName, pPinName, pLogPrefix, pType, true),
		mVideoFormat(pVideoFormat),
		mSignalledFormat(pVideoFormat.pixelFormat),
		mFormatFallbacks(std::move(pFallbacks))
	{
	}

	// CSourceStream
	HRESULT GetMediaType(int iPosition, __inout CMediaType* pMediaType) override
	{
		CAutoLock lock(m_pFilter->pStateLock());
		if (iPosition < 0)
		{
			return E_INVALIDARG;
		}
		switch (iPosition)
		{
		case 0:
			VideoFormatToMediaType(pMediaType, &mVideoFormat);
			return S_OK;
		case 1:
			const auto s = mFormatFallbacks.find(mSignalledFormat);
			if (s == mFormatFallbacks.end())
			{
				return VFW_S_NO_MORE_ITEMS;
			}
			auto fallbackPixelFormat = s->second.first;
			auto fallbackVideoFormat = mVideoFormat;
			fallbackVideoFormat.pixelFormat = std::move(fallbackPixelFormat);
			fallbackVideoFormat.CalculateDimensions();
			VideoFormatToMediaType(pMediaType, &fallbackVideoFormat);
			return S_OK;
		}
		return VFW_S_NO_MORE_ITEMS;
	}

	// IAMStreamConfig
	HRESULT STDMETHODCALLTYPE GetNumberOfCapabilities(int* piCount, int* piSize) override;
	HRESULT STDMETHODCALLTYPE GetStreamCaps(int iIndex, AM_MEDIA_TYPE** pmt, BYTE* pSCC) override;
	// CapturePin
	bool ProposeBuffers(ALLOCATOR_PROPERTIES* pProperties) override;

	void VideoFormatToMediaType(CMediaType* pmt, video_format* videoFormat) const;
	bool ShouldChangeMediaType(video_format* newVideoFormat, bool pixelFallBackIsActive = false);
	HRESULT DoChangeMediaType(const CMediaType* pNewMt, const video_format* newVideoFormat);
	virtual void UpdateDisplayStatus() = 0;

	virtual void OnChangeMediaType()
	{
		if (mHasSignal)
		{
			DoSwitchMode();
		}
	}

	virtual void DoSwitchMode() = 0;

	video_format mVideoFormat{};
	pixel_format mSignalledFormat{NA};
	pixel_format_fallbacks mFormatFallbacks{};
	// makes the next ShouldChangeMediaType reconnect whatever the format, set on leaving pattern mode as the live
	// format can equal the pattern format while the frames must still be written differently; cleared once the
	// media type has changed
	bool mForceReconnect{false};
};

template <class F, typename VF>
class hdmi_video_capture_pin : public video_capture_pin
{
public:
	hdmi_video_capture_pin(HRESULT* phr, F* pParent, LPCSTR pObjectName, LPCWSTR pPinName, std::string pLogPrefix,
	                       video_format pVideoFormat, pixel_format_fallbacks pFallbacks, device_type pType)
		: video_capture_pin(phr, pParent, pObjectName, pPinName, pLogPrefix, pVideoFormat, pFallbacks, pType),
		  mFilter(pParent),
		  mRateSwitcher(pLogPrefix, [this](const mode_switch_result& result)
		  {
			  mFilter->OnModeUpdated(result);
		  })
	{
	}

	~hdmi_video_capture_pin() override
	{
		if (mPatternTimer != nullptr)
		{
			CloseHandle(mPatternTimer);
		}
	}

	void UpdateFrameWriterStrategy()
	{
		auto search = mFormatFallbacks.find(mVideoFormat.pixelFormat);
		SetFrameWriterStrategy(search == mFormatFallbacks.end() ? STRAIGHT_THROUGH : search->second.second,
		                       mVideoFormat.pixelFormat);
	}

	void RecordLatency()
	{
		const bool windowComplete = mFrameTs.recordTo(mFrameMetrics);
		mFilter->OnVideoFrameMeasured(mFrameMetrics);
		if (windowComplete)
		{
			mFilter->RecordVideoFrameLatency(mFrameMetrics);
		}
	}

protected:
	F* mFilter;
	std::unique_ptr<IVideoFrameWriter<VF>> mFrameWriter;
	frame_writer_strategy mFrameWriterStrategy{UNKNOWN};
	AsyncModeSwitcher mRateSwitcher;

	virtual void OnFrameWriterStrategyUpdated()
	{
		switch (mFrameWriterStrategy)
		{
		case YUV2_YV16:
			mFrameWriter = std::make_unique<yuv2_yv16<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case V210_P210:
			mFrameWriter = std::make_unique<v210_p210<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case R210_BGR48:
			mFrameWriter = std::make_unique<r210_rgb48<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case BGR10_BGR48:
			mFrameWriter = std::make_unique<bgr10_rgb48<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case Y210_P210:
			mFrameWriter = std::make_unique<y210_p210<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case YUY2_YV16:
			mFrameWriter = std::make_unique<yuy2_yv16<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		case UYVY_YV16:
			mFrameWriter = std::make_unique<uyvy_yv16<VF>>(mLogData, mVideoFormat.cx, mVideoFormat.cy);
			break;
		default:
			// ugly back to workaround inability of c++ to call pure virtual function
			;
		}
	}

	void SetFrameWriterStrategy(const frame_writer_strategy newStrategy, const pixel_format& signalledFormat)
	{
		mSignalledFormat = signalledFormat;

		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] Updating conversion strategy from {} to {}", mLogData.prefix,
		             to_string(mFrameWriterStrategy), to_string(newStrategy));
		#endif
		mFrameWriterStrategy = newStrategy;

		OnFrameWriterStrategyUpdated();
	}

	boolean IsFallbackActive(const video_format* newVideoFormat) const
	{
		if (newVideoFormat->pixelFormat.format != mVideoFormat.pixelFormat.format)
		{
			auto search = mFormatFallbacks.find(newVideoFormat->pixelFormat);
			if (search != mFormatFallbacks.end())
			{
				auto fallbackPixelFormat = search->second.first;
				if (fallbackPixelFormat.format == mVideoFormat.pixelFormat.format)
				{
					if (newVideoFormat->cx == mVideoFormat.cx && newVideoFormat->cy == mVideoFormat.cy)
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	void DoSwitchMode() override
	{
		bool enabled;
		mFilter->IsRefreshRateSwitchEnabled(&enabled);
		if (enabled)
		{
			auto target = mVideoFormat.CalcRefreshRate();

			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Triggering refresh rate change to {} Hz", mLogData.prefix, target);
			#endif

			mRateSwitcher.PutThreadMsg(REFRESH_RATE, target, nullptr);
		}

		mFilter->IsHdrProfileSwitchEnabled(&enabled);
		if (enabled)
		{
			auto profileId = mFilter->GetMCProfileId(mVideoFormat.hdrMeta.transferFunction != 4);
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Triggering MC JRVR profile change to {}", mLogData.prefix, profileId);
			#endif
			mRateSwitcher.PutThreadMsg(MC_PROFILE, profileId, nullptr);
		}
	}

	void UpdateDisplayStatus() override
	{
		auto values = mode_switch::GetDisplayStatus();
		const mode_switch_result res = {
			.request = REFRESH_RATE,
			.rateSwitch{
				.displayStatus = std::get<0>(values),
				.refreshRate = std::get<1>(values)
			}
		};
		mFilter->OnModeUpdated(res);
	}

	void GetReferenceTime(REFERENCE_TIME* rt) const override
	{
		mFilter->GetReferenceTime(rt);
	}

	void AppendHdrSideDataIfNecessary(IMediaSample* pms, long long endTime)
	{
		// Update once per second at most
		if (endTime > mLastSentHdrMetaAt + dshowTicksPerSecond)
		{
			mLastSentHdrMetaAt = endTime;
			if (mVideoFormat.hdrMeta.exists())
			{
				// This can fail if you have a filter behind this which does not understand side data
				IMediaSideData* pMediaSideData = nullptr;
				if (SUCCEEDED(pms->QueryInterface(&pMediaSideData)))
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Updating HDR meta in frame {}, last update at {}",
					             mLogData.prefix, mFrameCounter, mLastSentHdrMetaAt);
					#endif

					MediaSideDataHDR hdr;
					ZeroMemory(&hdr, sizeof(hdr));

					hdr.display_primaries_x[0] = mVideoFormat.hdrMeta.g_primary_x;
					hdr.display_primaries_x[1] = mVideoFormat.hdrMeta.b_primary_x;
					hdr.display_primaries_x[2] = mVideoFormat.hdrMeta.r_primary_x;
					hdr.display_primaries_y[0] = mVideoFormat.hdrMeta.g_primary_y;
					hdr.display_primaries_y[1] = mVideoFormat.hdrMeta.b_primary_y;
					hdr.display_primaries_y[2] = mVideoFormat.hdrMeta.r_primary_y;

					hdr.white_point_x = mVideoFormat.hdrMeta.whitepoint_x;
					hdr.white_point_y = mVideoFormat.hdrMeta.whitepoint_y;

					hdr.max_display_mastering_luminance = mVideoFormat.hdrMeta.maxDML;
					hdr.min_display_mastering_luminance = mVideoFormat.hdrMeta.minDML;

					pMediaSideData->SetSideData(IID_MediaSideDataHDR, reinterpret_cast<const BYTE*>(&hdr),
					                            sizeof(hdr));

					MediaSideDataHDRContentLightLevel hdrLightLevel;
					ZeroMemory(&hdrLightLevel, sizeof(hdrLightLevel));

					hdrLightLevel.MaxCLL = mVideoFormat.hdrMeta.maxCLL;
					hdrLightLevel.MaxFALL = mVideoFormat.hdrMeta.maxFALL;

					pMediaSideData->SetSideData(IID_MediaSideDataHDRContentLightLevel,
					                            reinterpret_cast<const BYTE*>(&hdrLightLevel),
					                            sizeof(hdrLightLevel));
					pMediaSideData->Release();

					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: R {:.4f} {:.4f}", mLogData.prefix,
					             hdr.display_primaries_x[2], hdr.display_primaries_y[2]);
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: G {:.4f} {:.4f}", mLogData.prefix,
					             hdr.display_primaries_x[0], hdr.display_primaries_y[0]);
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: B {:.4f} {:.4f}", mLogData.prefix,
					             hdr.display_primaries_x[1], hdr.display_primaries_y[1]);
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: W {:.4f} {:.4f}", mLogData.prefix,
					             hdr.white_point_x, hdr.white_point_y);
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: DML {} {}", mLogData.prefix,
					             hdr.min_display_mastering_luminance, hdr.max_display_mastering_luminance);
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR meta: MaxCLL/MaxFALL {} {}", mLogData.prefix,
					             hdrLightLevel.MaxCLL, hdrLightLevel.MaxFALL);
					#endif

					mFilter->OnHdrUpdated(&hdr, &hdrLightLevel);
				}
				else
				{
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger,
					            "[{}] HDR meta to send via MediaSideDataHDR but not supported by MediaSample",
					            mLogData.prefix);
					#endif
				}
			}
			else
			{
				mFilter->OnHdrUpdated(nullptr, nullptr);
			}
		}
	}

	void LogHdrMetaIfPresent(const video_format* newVideoFormat) const
	{
		#ifndef NO_LOGGING
		logHdrMeta(newVideoFormat->hdrMeta, mVideoFormat.hdrMeta, mLogData);
		#endif
	}

	HRESULT OnVideoSignal(video_format newVideoFormat)
	{
		auto retVal = S_RECONNECTION_UNNECESSARY;

		#ifndef NO_LOGGING
		LogHdrMetaIfPresent(&newVideoFormat);
		#endif

		if (ShouldChangeMediaType(&newVideoFormat, IsFallbackActive(&newVideoFormat)))
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] VideoFormat changed! Attempting to reconnect", mLogData.prefix);
			#endif

			CMediaType proposedMediaType(m_mt);
			VideoFormatToMediaType(&proposedMediaType, &newVideoFormat);

			auto hr = DoChangeMediaType(&proposedMediaType, &newVideoFormat);
			auto reconnected = SUCCEEDED(hr);
			auto signalledFormat = newVideoFormat.pixelFormat;
			if (reconnected)
			{
				retVal = S_OK;
				SetFrameWriterStrategy(STRAIGHT_THROUGH, signalledFormat);
			}
			else
			{
				auto search = mFormatFallbacks.find(newVideoFormat.pixelFormat);
				if (search != mFormatFallbacks.end())
				{
					auto fallbackPixelFormat = search->second.first;

					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger,
					            "[{}] VideoFormat changed but not able to reconnect! [Result: {:#08x}] Attempting fallback format {}",
					            mLogData.prefix, static_cast<unsigned long>(hr), fallbackPixelFormat.name);
					#endif

					auto fallbackVideoFormat = std::move(newVideoFormat);
					fallbackVideoFormat.pixelFormat = std::move(fallbackPixelFormat);
					fallbackVideoFormat.CalculateDimensions();

					CMediaType fallbackMediaType(m_mt);
					VideoFormatToMediaType(&fallbackMediaType, &fallbackVideoFormat);

					hr = DoChangeMediaType(&fallbackMediaType, &fallbackVideoFormat);
					reconnected = SUCCEEDED(hr);
					if (reconnected)
					{
						auto strategy = search->second.second;

						#ifndef NO_LOGGING
						LOG_WARNING(mLogData.logger,
						            "[{}] VideoFormat changed and fallback format {} required to reconnect, updating frame conversion strategy to {}",
						            mLogData.prefix, fallbackVideoFormat.pixelFormat.name, to_string(strategy));
						#endif

						SetFrameWriterStrategy(search->second.second, signalledFormat);

						retVal = S_OK;
					}
					else
					{
						#ifndef NO_LOGGING
						LOG_WARNING(mLogData.logger,
						            "[{}] VideoFormat changed but fallback format also not able to reconnect! Will retry after backoff [Result: {:#08x}]",
						            mLogData.prefix, static_cast<unsigned long>(hr),
						            fallbackVideoFormat.pixelFormat.name);
						#endif

						retVal = E_FAIL;
					}
				}
				else
				{
					#ifndef NO_LOGGING
					LOG_ERROR(mLogData.logger,
					          "[{}] VideoFormat changed but not able to reconnect! Will retry after backoff [Result: {:#08x}]",
					          mLogData.prefix, static_cast<unsigned long>(hr));
					#endif

					retVal = E_FAIL;
				}
			}
			if (reconnected) mFilter->OnVideoFormatLoaded(&mVideoFormat);
		}
		return retVal;
	}

	//////////////////////////////////////////////////////////////////////////
	//  Pattern mode: frames generated by the filter replace the captured ones
	//////////////////////////////////////////////////////////////////////////

	// the synthetic format patterns are delivered in
	static video_format PatternVideoFormat(const pattern_config& config)
	{
		video_format vf;
		vf.pixelFormat = RGB48;
		vf.cx = config.width;
		vf.cy = config.height;
		vf.fps = config.fpsMillihz / 1000.0;
		vf.frameInterval = std::llround(static_cast<double>(dshowTicksPerSecond) / vf.fps);
		const auto g = std::gcd(config.width, config.height);
		vf.aspectX = config.width / g;
		vf.aspectY = config.height / g;
		vf.quantisation = config.fullRange ? QUANTISATION_FULL : QUANTISATION_LIMITED;
		vf.saturation = SATURATION_UNKNOWN;
		vf.hdrMeta = {};
		switch (config.signal)
		{
		case pattern_signal::SDR709:
			vf.colourFormat = REC709;
			vf.colourFormatName = "REC709";
			vf.hdrMeta.transferFunction = 4;
			break;
		case pattern_signal::SDR2020:
			vf.colourFormat = BT2020;
			vf.colourFormatName = "BT2020";
			vf.hdrMeta.transferFunction = 4;
			break;
		case pattern_signal::HDR10:
			vf.colourFormat = BT2020;
			vf.colourFormatName = "BT2020";
			vf.hdrMeta.transferFunction = 15;
			vf.hdrMeta.r_primary_x = 0.708;
			vf.hdrMeta.r_primary_y = 0.292;
			vf.hdrMeta.g_primary_x = 0.170;
			vf.hdrMeta.g_primary_y = 0.797;
			vf.hdrMeta.b_primary_x = 0.131;
			vf.hdrMeta.b_primary_y = 0.046;
			vf.hdrMeta.whitepoint_x = 0.3127;
			vf.hdrMeta.whitepoint_y = 0.3290;
			vf.hdrMeta.minDML = 0.005;
			vf.hdrMeta.maxDML = config.maxLuminance;
			vf.hdrMeta.maxCLL = config.maxLuminance;
			vf.hdrMeta.maxFALL = config.maxLuminance;
			break;
		case pattern_signal::HLG:
			vf.colourFormat = BT2020;
			vf.colourFormatName = "BT2020";
			vf.hdrMeta.transferFunction = 16;
			break;
		}
		vf.CalculateDimensions();
		return vf;
	}

	/**
	 * Call at the top of each GetDeliveryBuffer attempt, after the stream state checks. While pattern mode is on it
	 * reconnects in the pattern format if needed, waits for the next frame time and gets a delivery buffer.
	 * @param hr the result of getting the buffer when pattern mode is on.
	 * @return false if pattern mode is off, the caller then carries on capturing.
	 */
	bool TryPatternDelivery(IMediaSample** ppSample, REFERENCE_TIME* pStartTime, REFERENCE_TIME* pEndTime,
	                        DWORD dwFlags, HRESULT& hr)
	{
		mPatternFrame = mFilter->Pattern().Current();
		if (!mPatternFrame.active)
		{
			if (mPatternOutput)
			{
				LeavePatternMode();
			}
			return false;
		}
		if (!mPatternOutput || mPatternFrame.config != mPatternOutputConfig)
		{
			if (!EnterPatternFormat())
			{
				return false;
			}
		}
		OnPatternFrame();
		WaitForPatternFrame();
		hr = video_capture_pin::GetDeliveryBuffer(ppSample, pStartTime, pEndTime, dwFlags);
		if (SUCCEEDED(hr))
		{
			mPatternDelivery = true;
			if (mFirst)
			{
				// a new pin thread, e.g. playback stopped and started again while in pattern mode
				OnChangeMediaType();
			}
		}
		return true;
	}

	// call from FillBuffer, true if the sample is a pattern frame and has been filled (hr says how)
	bool TryFillPatternBuffer(IMediaSample* pms, HRESULT& hr)
	{
		if (!mPatternDelivery)
		{
			return false;
		}
		mPatternDelivery = false;
		hr = FillPatternBuffer(pms);
		return true;
	}

	void OnSampleDelivered() override
	{
		if (mPatternDeliveredSeq != 0)
		{
			mFilter->Pattern().OnDelivered(mPatternDeliveredSeq);
			mPatternDeliveredSeq = 0;
		}
	}

	// before the first pattern frame, e.g. to let a capture in flight complete
	virtual void OnPatternModeEntering()
	{
	}

	// once per pattern frame, e.g. to keep the input status current
	virtual void OnPatternFrame()
	{
	}

private:
	bool EnterPatternFormat()
	{
		const auto& config = mPatternFrame.config;
		if (!mPatternOutput)
		{
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Entering pattern mode {}x{} @ {:.3f} Hz {} {}", mLogData.prefix,
			         config.width, config.height, config.fpsMillihz / 1000.0, to_string(config.signal),
			         config.fullRange ? "full" : "limited");
			#endif
			OnPatternModeEntering();
		}
		auto vf = PatternVideoFormat(config);
		// the refresh rate and JRVR profile switches only happen with a signal
		mHasSignal = true;
		if (ShouldChangeMediaType(&vf))
		{
			CMediaType proposed(m_mt);
			VideoFormatToMediaType(&proposed, &vf);
			const auto hr = DoChangeMediaType(&proposed, &vf);
			if (FAILED(hr))
			{
				#ifndef NO_LOGGING
				LOG_ERROR(mLogData.logger, "[{}] Renderer rejected the pattern format [{:#08x}]", mLogData.prefix,
				          static_cast<unsigned long>(hr));
				#endif
				mFilter->Pattern().Fail(std::format("The renderer did not accept {}x{} @ {:.3f} Hz RGB48 ({:#08x})",
				                                    config.width, config.height, config.fpsMillihz / 1000.0,
				                                    static_cast<unsigned long>(hr)));
				if (mPatternOutput)
				{
					LeavePatternMode();
				}
				return false;
			}
			mFilter->OnVideoFormatLoaded(&mVideoFormat);
		}
		mPatternOutput = true;
		mPatternOutputConfig = config;
		mPatternBuffers.clear();
		mPatternStride = mVideoFormat.lineLength;
		mPatternDiscontinuity = true;
		mPatternNextDue = 0;
		// HDR metadata (or its absence) is sent with the first frame
		mLastSentHdrMetaAt = 0;
		ResizeMetrics(mVideoFormat.fps);
		return true;
	}

	void LeavePatternMode()
	{
		#ifndef NO_LOGGING
		LOG_INFO(mLogData.logger, "[{}] Leaving pattern mode", mLogData.prefix);
		#endif
		mPatternOutput = false;
		mPatternDelivery = false;
		mPatternBuffers.clear();
		mLastSentHdrMetaAt = 0;
		// the captured format may equal the pattern format but the frame writer must still be reset
		mForceReconnect = true;
	}

	void WaitForPatternFrame()
	{
		if (mPatternTimer == nullptr)
		{
			mPatternTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
			                                       TIMER_ALL_ACCESS);
			if (mPatternTimer == nullptr)
			{
				// older Windows, ~1ms resolution is still fine for a static picture
				mPatternTimer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
			}
		}
		const auto interval = mVideoFormat.frameInterval;
		const auto now = high_res_now();
		if (mPatternNextDue == 0 || mPatternNextDue < now - interval)
		{
			// the first frame, or more than a frame late (e.g. the renderer blocked), so start again from now
			mPatternNextDue = now;
		}
		const auto wait = mPatternNextDue - now;
		if (wait > 0 && mPatternTimer != nullptr)
		{
			LARGE_INTEGER due;
			due.QuadPart = -wait;
			if (SetWaitableTimer(mPatternTimer, &due, 0, nullptr, nullptr, FALSE))
			{
				WaitForSingleObject(mPatternTimer, 1000);
			}
		}
		mPatternNextDue += interval;
	}

	HRESULT FillPatternBuffer(IMediaSample* pms)
	{
		BYTE* data = nullptr;
		if (FAILED(pms->GetPointer(&data)) || data == nullptr)
		{
			return S_FALSE;
		}
		const auto cx = mVideoFormat.cx;
		const auto cy = mVideoFormat.cy;
		// the renderer may ask for wider rows by attaching a media type to a sample
		AM_MEDIA_TYPE* mt = nullptr;
		if (pms->GetMediaType(&mt) == S_OK && mt != nullptr)
		{
			if (mt->formattype == FORMAT_VIDEOINFO2 && mt->cbFormat >= sizeof(VIDEOINFOHEADER2))
			{
				const auto* vih = reinterpret_cast<VIDEOINFOHEADER2*>(mt->pbFormat);
				const auto width = vih->bmiHeader.biWidth;
				mPatternStride = static_cast<DWORD>(std::max(width, static_cast<LONG>(cx))) * 6;
				mPatternBuffers.clear();
			}
			DeleteMediaType(mt);
		}
		const auto stride = std::max<DWORD>(mPatternStride, static_cast<DWORD>(cx) * 6);
		if (static_cast<size_t>(pms->GetSize()) < static_cast<size_t>(stride) * cy)
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Pattern sample too small ({} < {})", mLogData.prefix, pms->GetSize(),
			            static_cast<size_t>(stride) * cy);
			#endif
			return S_FALSE;
		}
		// buffers from another allocator are different memory
		if (m_pAllocator != mPatternAllocator)
		{
			mPatternBuffers.clear();
			mPatternAllocator = m_pAllocator;
		}
		// a recycled sample that already holds this pattern needs no writing, so measuring a patch costs almost no
		// memory bandwidth even at 4K60
		auto held = std::ranges::find_if(mPatternBuffers, [data](const pattern_buffer& b) { return b.data == data; });
		if (held == mPatternBuffers.end())
		{
			mPatternBuffers.push_back({data, 0});
			held = mPatternBuffers.end() - 1;
		}
		if (held->seq != mPatternFrame.seq)
		{
			pattern_render::render_rgb48(mPatternFrame.pat, cx, cy, mPatternOutputConfig.fullRange,
			                             reinterpret_cast<uint16_t*>(data), stride);
			held->seq = mPatternFrame.seq;
		}
		pms->SetActualDataLength(static_cast<long>(static_cast<size_t>(stride) * cy));

		mFrameCounter++;
		int64_t now;
		GetReferenceTime(&now);
		auto endTime = now;
		auto startTime = endTime - mVideoFormat.frameInterval;
		mPreviousFrameTime = mCurrentFrameTime;
		mCurrentFrameTime = endTime;
		pms->SetTime(&startTime, &endTime);
		pms->SetSyncPoint(TRUE);
		pms->SetDiscontinuity(mPatternDiscontinuity);
		mPatternDiscontinuity = false;
		if (mUpdatedMediaType)
		{
			CMediaType cmt(m_mt);
			AM_MEDIA_TYPE* sendMediaType = CreateMediaType(&cmt);
			pms->SetMediaType(sendMediaType);
			DeleteMediaType(sendMediaType);
			mUpdatedMediaType = false;
		}
		AppendHdrSideDataIfNecessary(pms, endTime);

		if (S_FALSE == HandleStreamStateChange(pms))
		{
			return S_FALSE;
		}
		mPatternDeliveredSeq = mPatternFrame.seq;
		return S_OK;
	}

	struct pattern_buffer
	{
		const BYTE* data;
		uint64_t seq;
	};

	// the output is in the pattern format
	bool mPatternOutput{false};
	// the sample being delivered is a pattern frame
	bool mPatternDelivery{false};
	bool mPatternDiscontinuity{false};
	pattern_frame mPatternFrame{};
	pattern_config mPatternOutputConfig{};
	// the pattern in the sample just filled, reported once it is accepted downstream
	uint64_t mPatternDeliveredSeq{0};
	HANDLE mPatternTimer{nullptr};
	int64_t mPatternNextDue{0};
	DWORD mPatternStride{0};
	// the pattern each sample buffer last held
	std::vector<pattern_buffer> mPatternBuffers{};
	IMemAllocator* mPatternAllocator{nullptr};

protected:
};

#endif
