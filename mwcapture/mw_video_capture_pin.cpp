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
#define NOMINMAX // quill does not compile without this

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "mw_video_capture_pin.h"
#include "straight_through.h"
#include <array>
#include <format>
#include <memory>

magewell_video_capture_pin::video_capture::video_capture(magewell_video_capture_pin* pin, HCHANNEL hChannel) :
	pin(pin),
	mLogData(pin->mLogData)
{
	// the DV tunnel is captured exactly as sent and decoded on the CPU, not captured in the output format
	const auto& captureFormat = pin->mVideoFormat.dvTunnel ? pin->mVideoFormat.dvCaptureFormat : pin->mSignalledFormat;

	#ifndef NO_LOGGING
	int64_t now;
	pin->GetReferenceTime(&now);
	LOG_INFO(mLogData.logger, "[{}] MWCreateVideoCapture [{}x{} '{}' {}] at {} (sessionID: {})", mLogData.prefix,
	         pin->mVideoFormat.cx, pin->mVideoFormat.cy, captureFormat.name,
	         pin->mVideoFormat.frameInterval, now, pin->mCaptureSessionId);
	#endif

	mEvent = MWCreateVideoCapture(hChannel, pin->mVideoFormat.cx, pin->mVideoFormat.cy,
	                              captureFormat.fourcc, pin->mVideoFormat.frameInterval, CaptureFrame,
	                              pin);
	#ifndef NO_LOGGING
	if (mEvent == nullptr)
	{
		LOG_ERROR(mLogData.logger, "[{}] MWCreateVideoCapture failed [{}x{} '{}' {}]", mLogData.prefix,
		          pin->mVideoFormat.cx, pin->mVideoFormat.cy, captureFormat.name,
		          pin->mVideoFormat.frameInterval);
	}
	#endif
}

magewell_video_capture_pin::video_capture::~video_capture()
{
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Closing capture sessionID {}", mLogData.prefix, pin->mCaptureSessionId);
	#endif

	if (mEvent != nullptr)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] Ready to MWDestoryVideoCapture", mLogData.prefix);
		#endif

		const auto hr = MWDestoryVideoCapture(mEvent);
		mEvent = nullptr;

		#ifndef NO_LOGGING
		if (MW_SUCCEEDED == hr)
		{
			LOG_INFO(mLogData.logger, "[{}] MWDestoryVideoCapture complete", mLogData.prefix);
		}
		else
		{
			LOG_WARNING(mLogData.logger, "[{}] MWDestoryVideoCapture failed", mLogData.prefix);
		}
		#endif
	}
}

//////////////////////////////////////////////////////////////////////////
//  magewell_video_capture_pin::eco_video_capture
//////////////////////////////////////////////////////////////////////////
magewell_video_capture_pin::eco_video_capture::eco_video_capture(magewell_video_capture_pin* pin, HCHANNEL hChannel) :
	pin(pin),
	mLogData(pin->mLogData),
	mChannel(hChannel)
{
	// the DV tunnel is captured exactly as sent and decoded on the CPU, not captured in the output format
	const auto& vf = pin->mVideoFormat;
	const auto& captureFormat = vf.dvTunnel ? vf.dvCaptureFormat : pin->mSignalledFormat;
	DWORD stride;
	DWORD imageSize;
	captureFormat.GetImageDimensions(vf.cx, vf.cy, &stride, &imageSize);

	// colour conversion is set for the channel rather than per frame, an RGB fourcc must be asked for in RGB even when
	// the signal is YCbCr and the DV tunnel must be captured with no conversion at all
	MWCAP_VIDEO_ECO_CAPTURE_SETTINGS settings{};
	if (MW_SUCCEEDED != MWGetVideoEcoCaptureSettings(hChannel, &settings))
	{
		settings.sContrast = 100;
		settings.sBrightness = 0;
		settings.sSaturation = 100;
		settings.sHue = 0;
	}
	if (vf.dvTunnel)
	{
		settings.colorFormat = static_cast<MWCAP_VIDEO_COLOR_FORMAT>(pin->mVideoSignal.signalStatus.colorFormat);
		settings.quantRange = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(pin->mVideoSignal.signalStatus.quantRange);
		settings.satRange = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(pin->mVideoSignal.signalStatus.satRange);
	}
	else
	{
		settings.colorFormat = captureFormat.GetBiCompression() == BI_RGB
			                       ? MWCAP_VIDEO_COLOR_FORMAT_RGB
			                       : static_cast<MWCAP_VIDEO_COLOR_FORMAT>(vf.colourFormat);
		settings.quantRange = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(vf.quantisation);
		settings.satRange = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(vf.saturation);
	}
	const auto settingsResult = MWSetVideoEcoCaptureSettings(hChannel, &settings);
	#ifndef NO_LOGGING
	if (settingsResult != MW_SUCCEEDED)
	{
		LOG_WARNING(mLogData.logger, "[{}] MWSetVideoEcoCaptureSettings failed ({})", mLogData.prefix,
		            static_cast<int>(settingsResult));
	}
	#endif
	pin->LogEcoCaptureSettings(hChannel);

	{
		// the pin delivers from this buffer, it must hold a whole frame as captured
		CAutoLock lck(&pin->mCaptureCritSec);
		if (pin->mCapturedFrame.capacity < imageSize)
		{
			pin->mCapturedFrame.reset(imageSize);
		}
	}

	mCaptureEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	mSignalEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	mExitEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);

	#ifndef NO_LOGGING
	int64_t now;
	pin->GetReferenceTime(&now);
	LOG_INFO(mLogData.logger,
	         "[{}] MWStartVideoEcoCapture [{}x{} '{}' stride {} size {}] at {} (sessionID: {})", mLogData.prefix,
	         vf.cx, vf.cy, captureFormat.name, stride, imageSize, now, pin->mCaptureSessionId);
	#endif

	MWCAP_VIDEO_ECO_CAPTURE_OPEN open{
		.hEvent = mCaptureEvent,
		.dwFOURCC = captureFormat.fourcc,
		.cx = static_cast<WORD>(vf.cx),
		.cy = static_cast<WORD>(vf.cy),
		// follow the input
		.llFrameDuration = -1
	};
	const auto startResult = MWStartVideoEcoCapture(hChannel, &open);
	if (startResult != MW_SUCCEEDED)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] MWStartVideoEcoCapture failed [{}x{} '{}'] ({})", mLogData.prefix, vf.cx,
		          vf.cy, captureFormat.name, static_cast<int>(startResult));
		#endif
		return;
	}
	mStarted = true;

	auto queued = 0;
	for (auto& frame : mFrames)
	{
		// the card writes into these directly so page align them
		frame.pvFrame = _aligned_malloc(imageSize, 4096);
		if (frame.pvFrame == nullptr)
		{
			break;
		}
		frame.cbFrame = imageSize;
		frame.cbStride = stride;
		// top down, as a Pro card captures, the media type says so for RGB
		frame.bBottomUp = FALSE;
		frame.deinterlaceMode = MWCAP_VIDEO_DEINTERLACE_BLEND;
		frame.pvContext = &frame;
		if (Queue(&frame))
		{
			queued++;
		}
	}
	#ifndef NO_LOGGING
	if (queued == 0)
	{
		LOG_ERROR(mLogData.logger, "[{}] No capture buffers could be queued, video capture will fail",
		          mLogData.prefix);
	}
	else
	{
		LOG_INFO(mLogData.logger, "[{}] Queued {} capture buffers of {} bytes", mLogData.prefix, queued, imageSize);
	}
	#endif

	// a signal change is otherwise only seen when the signal is next polled, after a frame or a timeout
	mSignalNotify = MWRegisterNotify(hChannel, mSignalEvent,
	                                 MWCAP_NOTIFY_VIDEO_SIGNAL_CHANGE | MWCAP_NOTIFY_VIDEO_INPUT_SOURCE_CHANGE);
	#ifndef NO_LOGGING
	if (!mSignalNotify)
	{
		LOG_WARNING(mLogData.logger, "[{}] Unable to MWRegisterNotify for video signal changes", mLogData.prefix);
	}
	#endif

	mThread = std::thread([this] { Run(); });
}

magewell_video_capture_pin::eco_video_capture::~eco_video_capture()
{
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Closing Eco capture sessionID {} after {} frames", mLogData.prefix,
	         pin->mCaptureSessionId, mFramesDelivered);
	#endif

	if (mThread.joinable())
	{
		SetEvent(mExitEvent);
		mThread.join();
	}
	if (mSignalNotify)
	{
		MWUnregisterNotify(mChannel, mSignalNotify);
	}
	if (mStarted)
	{
		// the card writes into the queued buffers until the capture stops
		const auto hr = MWStopVideoEcoCapture(mChannel);
		#ifndef NO_LOGGING
		if (hr != MW_SUCCEEDED)
		{
			LOG_WARNING(mLogData.logger, "[{}] MWStopVideoEcoCapture failed ({})", mLogData.prefix,
			            static_cast<int>(hr));
		}
		#endif
	}
	for (auto& frame : mFrames)
	{
		_aligned_free(frame.pvFrame);
		frame.pvFrame = nullptr;
	}
	for (auto* h : {mCaptureEvent, mSignalEvent, mExitEvent})
	{
		if (h)
		{
			CloseHandle(h);
		}
	}
}

bool magewell_video_capture_pin::eco_video_capture::Queue(MWCAP_VIDEO_ECO_CAPTURE_FRAME* frame)
{
	const auto hr = MWCaptureSetVideoEcoFrame(mChannel, frame);
	#ifndef NO_LOGGING
	if (hr != MW_SUCCEEDED)
	{
		LOG_WARNING(mLogData.logger, "[{}] MWCaptureSetVideoEcoFrame failed ({})", mLogData.prefix,
		            static_cast<int>(hr));
	}
	#endif
	return hr == MW_SUCCEEDED;
}

void magewell_video_capture_pin::eco_video_capture::Run()
{
	const HANDLE events[] = {mExitEvent, mCaptureEvent, mSignalEvent};
	while (true)
	{
		const auto dwRet = WaitForMultipleObjects(3, events, FALSE, 1000);
		if (dwRet == WAIT_OBJECT_0)
		{
			break;
		}
		if (dwRet == WAIT_OBJECT_0 + 2)
		{
			OnSignalNotify();
			continue;
		}
		if (dwRet == WAIT_TIMEOUT)
		{
			continue;
		}
		if (dwRet != WAIT_OBJECT_0 + 1)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Eco capture wait failed ({:#08x} {:#08x}), stopping capture",
			          mLogData.prefix, dwRet, GetLastError());
			#endif
			break;
		}
		// one event may cover more than one frame
		while (true)
		{
			MWCAP_VIDEO_ECO_CAPTURE_STATUS status{};
			if (MW_SUCCEEDED != MWGetVideoEcoCaptureStatus(mChannel, &status) || status.pvFrame == nullptr)
			{
				break;
			}
			Deliver(status);
			if (status.pvContext != nullptr)
			{
				Queue(static_cast<MWCAP_VIDEO_ECO_CAPTURE_FRAME*>(status.pvContext));
			}
		}
	}
}

void magewell_video_capture_pin::eco_video_capture::Deliver(const MWCAP_VIDEO_ECO_CAPTURE_STATUS& status)
{
	// llTimestamp is not documented as being in the same domain as the reference clock so time arrival as USB does
	int64_t now;
	pin->GetReferenceTime(&now);

	const auto* frame = static_cast<const MWCAP_VIDEO_ECO_CAPTURE_FRAME*>(status.pvContext);
	const auto length = frame != nullptr ? frame->cbFrame : 0;

	#ifndef NO_LOGGING
	LogTimestamp(status.llTimestamp, now, length);
	#endif
	mFramesDelivered++;

	CAutoLock lck(&pin->mCaptureCritSec);

	if (length == 0 || length > pin->mCapturedFrame.capacity)
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] Ignoring Eco frame of {} bytes, capture buffer holds {}", mLogData.prefix,
		            length, pin->mCapturedFrame.capacity);
		#endif
		return;
	}

	memcpy(pin->mCapturedFrame.data, status.pvFrame, length);
	pin->mCapturedFrame.length = length;

	pin->mFrameTs.snap(now, BUFFERING);

	if (!SetEvent(pin->mNotifyEvent))
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] Failed to notify on frame {:#08x}", mLogData.prefix, GetLastError());
		#endif
	}
	else
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] Notifying frame at {} (sz: {}, ts: {})", mLogData.prefix,
		             pin->mFrameTs.get(BUFFERING), length, status.llTimestamp);
		#endif
	}
}

void magewell_video_capture_pin::eco_video_capture::LogTimestamp(LONGLONG timestamp, int64_t now, DWORD length)
{
	#ifndef NO_LOGGING
	// whether llTimestamp is the device clock (as MWGetDeviceTime) is undocumented, if it is then device time -
	// timestamp is the small, steady time from the frame landing to this thread seeing it
	LONGLONG deviceTime{0};
	MWGetDeviceTime(mChannel, &deviceTime);
	const auto age = deviceTime - timestamp;
	auto& st = mTimestampStats;
	if (mFramesDelivered < 5)
	{
		LOG_INFO(mLogData.logger,
		         "[{}] Eco frame {} [bytes: {}, timestamp: {}, device time: {}, reference time: {}, device time - timestamp: {}, timestamp interval: {}]",
		         mLogData.prefix, mFramesDelivered, length, timestamp, deviceTime, now, age,
		         st.lastTimestamp == 0 ? 0 : timestamp - st.lastTimestamp);
	}
	if (st.lastTimestamp != 0)
	{
		const auto interval = timestamp - st.lastTimestamp;
		const auto arrivalInterval = now - st.lastArrival;
		st.minInterval = std::min(st.minInterval, interval);
		st.maxInterval = std::max(st.maxInterval, interval);
		st.sumInterval += interval;
		st.minArrivalInterval = std::min(st.minArrivalInterval, arrivalInterval);
		st.maxArrivalInterval = std::max(st.maxArrivalInterval, arrivalInterval);
		st.sumArrivalInterval += arrivalInterval;
		st.minAge = std::min(st.minAge, age);
		st.maxAge = std::max(st.maxAge, age);
		st.sumAge += age;
		st.count++;
	}
	st.lastTimestamp = timestamp;
	st.lastArrival = now;
	if (st.count >= 600)
	{
		LOG_INFO(mLogData.logger,
		         "[{}] Eco timestamps over {} frames [timestamp interval: {}/{}/{}, arrival interval: {}/{}/{}, device time - timestamp: {}/{}/{}] (min/avg/max, 100ns, expected interval {})",
		         mLogData.prefix, st.count, st.minInterval, st.sumInterval / st.count, st.maxInterval,
		         st.minArrivalInterval, st.sumArrivalInterval / st.count, st.maxArrivalInterval, st.minAge,
		         st.sumAge / st.count, st.maxAge, pin->mVideoFormat.frameInterval);
		st = timestamp_stats{.lastTimestamp = timestamp, .lastArrival = now};
	}
	#endif
}

void magewell_video_capture_pin::eco_video_capture::OnSignalNotify()
{
	ULONGLONG statusBits{0};
	if (MW_SUCCEEDED != MWGetNotifyStatus(mChannel, mSignalNotify, &statusBits))
	{
		return;
	}
	if (statusBits & (MWCAP_NOTIFY_VIDEO_SIGNAL_CHANGE | MWCAP_NOTIFY_VIDEO_INPUT_SOURCE_CHANGE))
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] Video signal change ({:#x})", mLogData.prefix, statusBits);
		#endif
		// wake the pin so it reloads the signal now
		pin->mVideoSignalChanged = true;
		SetEvent(pin->mNotifyEvent);
	}
}

std::unique_ptr<magewell_video_capture_pin::capture_session> magewell_video_capture_pin::CreateCaptureSession()
{
	if (mFilter->GetDeviceType() == MW_ECO)
	{
		return std::make_unique<eco_video_capture>(this, mFilter->GetChannelHandle());
	}
	return std::make_unique<video_capture>(this, mFilter->GetChannelHandle());
}

void magewell_video_capture_pin::RestartCaptureSession()
{
	// stopped outside the lock as delivering a frame takes it
	mVideoCapture.reset();
	if (mFilter->GetDeviceType() == MW_ECO)
	{
		// trace builds only, needs the card to itself so must happen between captures
		mFilter->ProbeEcoFrames(mVideoSignal.signalStatus, mVideoSignal.inputStatus.hdmiStatus.byBitDepth,
		                        static_cast<int>(mVideoSignal.inputStatus.hdmiStatus.pixelEncoding));
	}
	{
		CAutoLock lck(&mCaptureCritSec);
		mCapturedFrame.reset(mVideoFormat.imageSize);
	}
	mVideoSignalChanged = false;
	mCaptureSessionId++;
	mVideoCapture = CreateCaptureSession();
}

//////////////////////////////////////////////////////////////////////////
//  magewell_video_capture_pin::VideoFrameGrabber
//////////////////////////////////////////////////////////////////////////
magewell_video_capture_pin::video_frame_grabber::video_frame_grabber(magewell_video_capture_pin* pin,
                                                                     HCHANNEL hChannel, device_type deviceType,
                                                                     IMediaSample* pms) :
	mLogData(pin->mLogData),
	hChannel(hChannel),
	deviceType(deviceType),
	pin(pin),
	pms(pms)
{
	this->pms->GetPointer(&pmsData);
}

magewell_video_capture_pin::video_frame_grabber::~video_frame_grabber() = default;

HRESULT magewell_video_capture_pin::video_frame_grabber::grab() const
{
	auto retVal = S_OK;
	auto hasFrame = false;
	auto proDevice = hasOnCardFrameStore(deviceType);
	auto mustExit = false;
	int64_t now;
	while (!hasFrame && !mustExit)
	{
		if (proDevice && pin->IsPipelinedCapture())
		{
			hasFrame = pin->GrabPipelined(hChannel, pms, mustExit);
		}
		else if (proDevice)
		{
			// a capture left in flight by the pipelined path must finish before another is started
			pin->DrainPendingCapture();
			auto hr = MWGetVideoBufferInfo(hChannel, &pin->mVideoSignal.bufferInfo);
			if (hr != MW_SUCCEEDED)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] Can't get VideoBufferInfo ({})", mLogData.prefix,
				             static_cast<int>(hr));
				#endif

				continue;
			}

			BYTE bufferedFrameIdx = pin->mHasSignal
				                        ? pin->mVideoSignal.bufferInfo.iNewestBuffering
				                        : MWCAP_VIDEO_FRAME_ID_NEWEST_BUFFERING;
			hr = MWGetVideoFrameInfo(hChannel, bufferedFrameIdx, &pin->mVideoSignal.frameInfo);
			if (hr != MW_SUCCEEDED)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] Can't get VideoFrameInfo ({})", mLogData.prefix,
				             static_cast<int>(hr));
				#endif

				continue;
			}

			pin->GetReferenceTime(&now);
			pin->mFrameTs.snap(now, READING);

			uint8_t* writeBuffer = pin->mFrameWriterStrategy == STRAIGHT_THROUGH ? pmsData : pin->mCapturedFrame.data;
			auto captureSize = pin->mVideoFormat.imageSize;
			auto captureStride = pin->mVideoFormat.lineLength;
			auto captureFourcc = pin->mVideoFormat.pixelFormat.fourcc;
			// the card converts to the requested fourcc using this colour format, so an RGB fourcc must be asked for in
			// RGB even when the signal is YCbCr (e.g. a bandwidth fallback from AYUV to BGR24)
			auto captureColourFormat = pin->mVideoFormat.pixelFormat.GetBiCompression() == BI_RGB
				                           ? MWCAP_VIDEO_COLOR_FORMAT_RGB
				                           : static_cast<MWCAP_VIDEO_COLOR_FORMAT>(pin->mVideoFormat.colourFormat);
			auto captureQuantisation = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(pin->mVideoFormat.quantisation);
			auto captureSaturation = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(pin->mVideoFormat.saturation);
			if (pin->mVideoFormat.dvTunnel)
			{
				// capture the tunnel exactly as sent, i.e. RGB in and out so the card does no conversion
				DWORD imageSize;
				BGR24.GetImageDimensions(pin->mVideoFormat.cx, pin->mVideoFormat.cy, &captureStride, &imageSize);
				auto& dvCapture = pin->mCaptureBuffers[0];
				if (dvCapture.size() < imageSize)
				{
					// growing may reallocate so it must not be pinned
					pin->Unpin(dvCapture.data());
					dvCapture.resize(imageSize);
				}
				pin->mDvCaptureStride = captureStride;
				writeBuffer = dvCapture.data();
				captureSize = imageSize;
				captureFourcc = BGR24.fourcc;
				captureColourFormat = static_cast<MWCAP_VIDEO_COLOR_FORMAT>(pin->mVideoSignal.signalStatus.colorFormat);
				captureQuantisation = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(pin->mVideoSignal.signalStatus.quantRange);
				captureSaturation = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(pin->mVideoSignal.signalStatus.satRange);
			}

			// samples from another allocator are different buffers, drop pins on any that may since have been freed
			if (pin->m_pAllocator != pin->mPinnedAllocator)
			{
				pin->UnpinAll();
				pin->mPinnedAllocator = pin->m_pAllocator;
			}
			if (writeBuffer == pmsData)
			{
				pin->PinForCapture(writeBuffer, static_cast<DWORD>(pms->GetSize()));
			}
			else if (writeBuffer == pin->mCaptureBuffers[0].data())
			{
				pin->PinForCapture(writeBuffer, static_cast<DWORD>(pin->mCaptureBuffers[0].size()));
			}
			else
			{
				pin->PinForCapture(writeBuffer, captureSize);
			}

			hr = MWCaptureVideoFrameToVirtualAddressEx(
				hChannel,
				pin->mHasSignal ? pin->mVideoSignal.bufferInfo.iNewestBuffering : MWCAP_VIDEO_FRAME_ID_NEWEST_BUFFERING,
				writeBuffer,
				captureSize,
				captureStride,
				FALSE,
				nullptr,
				captureFourcc,
				pin->mVideoFormat.cx,
				pin->mVideoFormat.cy,
				0,
				64,
				nullptr,
				nullptr,
				0,
				100,
				0,
				100,
				0,
				MWCAP_VIDEO_DEINTERLACE_BLEND,
				MWCAP_VIDEO_ASPECT_RATIO_IGNORE,
				nullptr,
				nullptr,
				pin->mVideoFormat.aspectX,
				pin->mVideoFormat.aspectY,
				captureColourFormat,
				captureQuantisation,
				captureSaturation
			);
			if (hr != MW_SUCCEEDED)
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger,
				            "[{}] Unexpected failed call to MWCaptureVideoFrameToVirtualAddressEx ({})",
				            mLogData.prefix,
				            static_cast<int>(hr));
				#endif
				break;
			}
			do
			{
				DWORD dwRet = WaitForSingleObject(pin->mCaptureEvent, 1000);
				auto skip = dwRet != WAIT_OBJECT_0;
				if (skip)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Unexpected capture event ({:#08x})", mLogData.prefix, dwRet);
					#endif

					if (dwRet == STATUS_TIMEOUT)
					{
						#ifndef NO_LOGGING
						LOG_TRACE_L1(mLogData.logger, "[{}] Wait for frame has timed out", mLogData.prefix);
						#endif
						mustExit = true;
						break;
					}

					if (pin->CheckStreamState(nullptr) == STREAM_DISCARDING)
					{
						mustExit = true;
						break;
					}
				}

				if (skip) continue;

				hr = MWGetVideoCaptureStatus(hChannel, &pin->mVideoSignal.captureStatus);

				#ifndef NO_LOGGING
				if (hr != MW_SUCCEEDED)
				{
					LOG_TRACE_L1(mLogData.logger, "[{}] MWGetVideoCaptureStatus failed ({})", mLogData.prefix,
					             static_cast<int>(hr));
				}
				#endif

				hasFrame = pin->mVideoSignal.captureStatus.bFrameCompleted;
			}
			while (hr == MW_SUCCEEDED && !hasFrame);

			if (hasFrame)
			{
				hr = MWGetVideoFrameInfo(hChannel, bufferedFrameIdx, &pin->mVideoSignal.frameInfo);
				if (hr != MW_SUCCEEDED)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Can't get VideoFrameInfo ({})", mLogData.prefix,
					             static_cast<int>(hr));
					#endif

					continue;
				}

				pin->mFrameTs.snap(pin->mVideoSignal.frameInfo.allFieldStartTimes[0], BUFFERING);
				pin->mFrameTs.snap(pin->mVideoSignal.frameInfo.allFieldBufferedTimes[0], BUFFERED);
				pin->GetReferenceTime(&now);
				pin->mFrameTs.snap(now, READ);
				pin->mFrameCounter++;

				if (pin->mVideoFormat.dvTunnel)
				{
					pin->WriteDvTunnelFrame(pin->mCaptureBuffers[0].data(), pin->mDvCaptureStride,
					                        pin->mCaptureBuffers[0].size(), false, pms);
				}
				else if (pin->mFrameWriterStrategy != STRAIGHT_THROUGH)
				{
					video_sample_buffer buffer{
						.index = pin->mFrameCounter,
						.data = pin->mCapturedFrame.data,
						.width = pin->mVideoFormat.cx,
						.height = pin->mVideoFormat.cy,
						.length = pin->mVideoFormat.imageSize
					};
					pin->mFrameWriter->WriteTo(&buffer, pms);
				}
				else if (pin->mHasSignal && pin->mVideoFormat.pixelFormat.format == pixel_format::BGR24
					&& pin->IsDvTunnelCandidate())
				{
					pin->ProbeDvTunnel(pmsData, pin->mVideoFormat.lineLength, false);
				}
			}
		}
		else
		{
			pin->GetReferenceTime(&now);

			CAutoLock lck(&pin->mCaptureCritSec);

			// RGB from a USB card is bottom-up, i.e. a positive biHeight as bottomUpDib is false, Eco is top down
			const bool bottomUp = !pin->mVideoFormat.bottomUpDib;
			auto pmsLen = pms->GetSize();
			if (pin->mVideoFormat.dvTunnel)
			{
				DWORD stride;
				DWORD imageSize;
				pin->mVideoFormat.dvCaptureFormat.GetImageDimensions(pin->mVideoFormat.cx, pin->mVideoFormat.cy,
				                                                     &stride, &imageSize);
				pin->WriteDvTunnelFrame(pin->mCapturedFrame.data, stride, pin->mCapturedFrame.length, bottomUp, pms);
				hasFrame = true;
				pin->mFrameTs.snap(now, READ);
				pin->mFrameCounter++;
			}
			else if (pmsLen < pin->mCapturedFrame.length)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger,
				             "[{}] MediaSample size too small, assume frame signal format change ({} vs {})",
				             mLogData.prefix, pmsLen, pin->mCapturedFrame.length);
				#endif
				BACKOFF;
			}
			else if (pin->mFrameWriterStrategy == STRAIGHT_THROUGH)
			{
				memcpy(pmsData, pin->mCapturedFrame.data, pin->mCapturedFrame.length);
				hasFrame = true;
				pin->mFrameTs.snap(now, READ);
				pin->mFrameCounter++;
				if (pin->mHasSignal && pin->mVideoFormat.pixelFormat.format == pixel_format::BGR24
					&& pin->mCapturedFrame.length >= pin->mVideoFormat.imageSize && pin->IsDvTunnelCandidate())
				{
					pin->ProbeDvTunnel(pmsData, pin->mVideoFormat.lineLength, bottomUp);
				}
			}
			else
			{
				video_sample_buffer buffer{
					.index = pin->mFrameCounter,
					.data = pin->mCapturedFrame.data,
					.width = pin->mVideoFormat.cx,
					.height = pin->mVideoFormat.cy,
					.length = pin->mCapturedFrame.length
				};
				pin->mFrameWriter->WriteTo(&buffer, pms);
				hasFrame = true;
				pin->mFrameTs.snap(now, READ);
				pin->mFrameCounter++;
			}
		}
	}
	if (hasFrame)
	{
		// in place byteswap so no need for frame conversion buffer
		if (pin->mVideoFormat.pixelFormat.format == pixel_format::AYUV)
		{
			// endianness is wrong on a per pixel basis
			uint32_t sampleIdx = 0;
			#ifdef __AVX__
			__m256i pixelEndianSwap = _mm256_set_epi8(
				12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3,
				12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3
			);
			const uint32_t chunks = pin->mVideoFormat.imageSize / 32;
			__m256i* chunkToProcess = reinterpret_cast<__m256i*>(pmsData);
			for (uint32_t i = 0; i < chunks; ++i)
			{
				__m256i swapped = _mm256_shuffle_epi8(_mm256_loadu_si256(chunkToProcess), pixelEndianSwap);
				_mm256_storeu_si256(chunkToProcess, swapped);
				sampleIdx += 8;
				chunkToProcess++;
			}
			#endif
			uint32_t* sampleToProcess = reinterpret_cast<uint32_t*>(pmsData);
			const uint32_t sz = pin->mVideoFormat.imageSize / 4;
			for (; sampleIdx < sz; sampleIdx++)
			{
				sampleToProcess[sampleIdx] = _byteswap_ulong(sampleToProcess[sampleIdx]);
			}
		}
		pin->GetReferenceTime(&now);
		pin->mFrameTs.snap(now, CONVERTED);
		pin->mFrameTs.end();

		pin->mPreviousFrameTime = pin->mCurrentFrameTime;
		pin->mCurrentFrameTime = pin->mFrameTs.get(BUFFERING);
		auto endTime = pin->mCurrentFrameTime;
		auto startTime = endTime - pin->mVideoFormat.frameInterval;
		auto missedFrame = (pin->mCurrentFrameTime - pin->mPreviousFrameTime) >= (pin->mVideoFormat.frameInterval * 2);

		pms->SetTime(&startTime, &endTime);
		pms->SetSyncPoint(TRUE);
		pms->SetDiscontinuity(missedFrame);

		if (pin->mUpdatedMediaType)
		{
			CMediaType cmt(pin->m_mt);
			AM_MEDIA_TYPE* sendMediaType = CreateMediaType(&cmt);
			pms->SetMediaType(sendMediaType);
			DeleteMediaType(sendMediaType);
			pin->mUpdatedMediaType = false;
		}
		pin->AppendHdrSideDataIfNecessary(pms, endTime);
		pin->AppendDvSideData(pms);
		pin->PublishDvStatus();
		pin->RecordLatency();
		pin->SnapTemperatureIfNecessary(endTime);

		#ifndef NO_LOGGING
		// the frame store timings are only available from a Pro card
		bool isPro = hasOnCardFrameStore(pin->mFilter->GetDeviceType());
		if (!pin->mLoggedLatencyHeader)
		{
			pin->mLoggedLatencyHeader = true;
			if (isPro)
			{
				LOG_TRACE_L1(mLogData.videoLat,
				             "idx,waiting,waitComplete,"
				             "bufferAllocated,buffering,buffered,"
				             "reading,read,converted,"
				             "sysTime,actualInterval,expectedInterval,"
				             "deltaInterval,imageSize,missedFrames,"
				             "startTime,endTime");
			}
			else
			{
				LOG_TRACE_L1(mLogData.videoLat,
				             "idx,waitComplete,buffering,"
				             "reading,read,converted,"
				             "sysTime,actualInterval,expectedInterval,"
				             "deltaInterval,imageSize,missedFrames,"
				             "startTime,endTime");
			}
		}
		auto frameInterval = pin->mCurrentFrameTime - pin->mPreviousFrameTime;
		auto sz = pms->GetSize();

		auto vf = pin->mVideoFormat;
		if (vf.imageSize != sz)
		{
			LOG_TRACE_L3(mLogData.logger, "[{}] Video format size mismatch (format: {} buffer: {})", mLogData.prefix,
			             vf.imageSize, sz);
		}
		auto ts = pin->mFrameTs;
		if (isPro)
		{
			LOG_TRACE_L1(mLogData.videoLat,
			             "{},{},{},"
			             "{},{},{},"
			             "{},{},{},"
			             "{},{},{},"
			             "{},{},{},"
			             "{},{}",
			             pin->mFrameCounter, ts.get(WAITING), ts.get(WAIT_COMPLETE),
			             ts.get(BUFFER_ALLOCATED), ts.get(BUFFERING), ts.get(BUFFERED),
			             ts.get(READING), ts.get(READ), ts.get(CONVERTED),
			             ts.get(COMPLETE), frameInterval, vf.frameInterval,
			             frameInterval - vf.frameInterval, vf.imageSize, missedFrame,
			             startTime, endTime);
		}
		else
		{
			LOG_TRACE_L1(mLogData.videoLat,
			             "{},{},{},"
			             "{},{},{},"
			             "{},{},{},"
			             "{},{},{},"
			             "{},{}",
			             pin->mFrameCounter, ts.get(WAIT_COMPLETE), ts.get(BUFFERING),
			             ts.get(READING), ts.get(READ), ts.get(CONVERTED),
			             ts.get(COMPLETE), frameInterval, vf.frameInterval,
			             frameInterval - vf.frameInterval, vf.imageSize, missedFrame,
			             startTime, endTime);
		}
		LOG_TRACE_L1(mLogData.logger, "[{}] Captured frame {} (signal? {})", mLogData.prefix, pin->mFrameCounter,
		             pin->mHasSignal);
		#endif
	}
	else
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] No frame loaded", mLogData.prefix);
		#endif
	}
	return retVal;
}

//////////////////////////////////////////////////////////////////////////
// magewell_video_capture_pin
//////////////////////////////////////////////////////////////////////////
magewell_video_capture_pin::magewell_video_capture_pin(HRESULT* phr, magewell_capture_filter* pParent, bool pPreview) :
	hdmi_video_capture_pin(
		phr,
		pParent,
		pPreview ? "VideoPreview" : "VideoCapture",
		pPreview ? L"Preview" : L"Capture",
		pPreview ? "VideoPreview" : "VideoCapture",
		video_format{},
		{
			{UYVY, {YV16, UYVY_YV16}},
			{YUY2, {YV16, YUY2_YV16}},
			{Y210, {P210, Y210_P210}},
			{BGR10, {RGB48, BGR10_BGR48}},
		},
		pParent->GetDeviceType()
	),
	mNotify(nullptr),
	mCaptureEvent(nullptr),
	mNotifyEvent(CreateEvent(nullptr, FALSE, FALSE, nullptr)),
	mPixelFormatMatrix(proPixelFormats)
{
	auto hChannel = mFilter->GetChannelHandle();

	if (isUsb(mFilter->GetDeviceType()))
	{
		if (MW_SUCCEEDED == MWUSBGetVideoOutputFOURCC(hChannel, &mUsbCaptureFormats.fourccs))
		{
			if (MW_SUCCEEDED == MWUSBGetVideoOutputFrameInterval(hChannel, &mUsbCaptureFormats.frameIntervals))
			{
				if (MW_SUCCEEDED == MWUSBGetVideoOutputFrameSize(hChannel, &mUsbCaptureFormats.frameSizes))
				{
					mUsbCaptureFormats.usb = true;
					#ifndef NO_LOGGING
					{
						std::string tmp{"['"};
						for (int i = 0; i < mUsbCaptureFormats.fourccs.byCount; i++)
						{
							if (i != 0) tmp += "', '";
							uint32_t adw_fourcc = mUsbCaptureFormats.fourccs.adwFOURCCs[i];
							tmp += static_cast<char>(adw_fourcc & 0xFF);
							tmp += static_cast<char>(adw_fourcc >> 8 & 0xFF);
							tmp += static_cast<char>(adw_fourcc >> 16 & 0xFF);
							tmp += static_cast<char>(adw_fourcc >> 24 & 0xFF);
						}
						tmp += "']";
						LOG_INFO(mLogData.logger, "[{}] USB colour formats {}", mLogData.prefix, tmp);
					}
					{
						std::string tmp{"['"};
						for (int i = 0; i < mUsbCaptureFormats.frameIntervals.byCount; i++)
						{
							if (i != 0) tmp += "', '";
							tmp += std::to_string(mUsbCaptureFormats.frameIntervals.adwIntervals[i]);
						}
						tmp += "']";
						LOG_INFO(mLogData.logger, "[{}] USB frame intervals {}", mLogData.prefix, tmp);
					}

					{
						std::string tmp{"['"};
						for (int i = 0; i < mUsbCaptureFormats.frameSizes.byCount; i++)
						{
							if (i != 0) tmp += "', '";
							auto sz = mUsbCaptureFormats.frameSizes.aSizes[i];
							tmp += std::to_string(sz.cx) + "x" + std::to_string(sz.cy);
						}
						tmp += "']";
						LOG_INFO(mLogData.logger, "[{}] USB frame sizes {}", mLogData.prefix, tmp);
					}
					#endif

					std::vector<DWORD> fourccs(mUsbCaptureFormats.fourccs.adwFOURCCs,
					                           std::end(mUsbCaptureFormats.fourccs.adwFOURCCs));
					mPixelFormatMatrix = generatePixelFormatMatrix(mFilter->GetDeviceType(), fourccs);
					LogPixelFormatMatrix();
				}
				else
				{
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger, "[{}] Could not load USB video frame sizes", mLogData.prefix);
					#endif
				}
			}
			else
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger, "[{}] Could not load USB video frame intervals", mLogData.prefix);
				#endif
			}
		}
		else
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Could not load USB video FourCCs", mLogData.prefix);
			#endif
		}
	}
	else if (mFilter->GetDeviceType() == MW_ECO)
	{
		mPixelFormatMatrix = generatePixelFormatMatrix(MW_ECO, mFilter->GetEcoFourccs());
		LogPixelFormatMatrix();
	}

	auto hr = LoadSignal(&hChannel);
	mFilter->OnVideoSignalLoaded(&mVideoSignal);

	if (SUCCEEDED(hr))
	{
		LoadFormat(&mVideoFormat, &mVideoSignal, &mUsbCaptureFormats);

		#ifndef NO_LOGGING
		LOG_WARNING(
			mLogData.logger,
			"[{}] Initialised video format {} x {} ({}:{}) @ {:.3f} Hz in {} bits ({} {} tf: {}) size {} bytes",
			mLogData.prefix, mVideoFormat.cx, mVideoFormat.cy, mVideoFormat.aspectX, mVideoFormat.aspectY,
			mVideoFormat.fps, mVideoFormat.pixelFormat.bitDepth, mVideoFormat.pixelFormat.name,
			mVideoFormat.colourFormatName, mVideoFormat.hdrMeta.transferFunction, mVideoFormat.imageSize);
		#endif
	}
	else
	{
		mVideoFormat.CalculateDimensions();

		#ifndef NO_LOGGING
		LOG_WARNING(
			mLogData.logger,
			"[{}] Initialised video format using defaults {} x {} ({}:{}) @ {.3f} Hz in {} bits ({} {} tf: {}) size {} bytes",
			mLogData.prefix, mVideoFormat.cx, mVideoFormat.cy, mVideoFormat.aspectX, mVideoFormat.aspectY,
			mVideoFormat.fps, mVideoFormat.pixelFormat.bitDepth, mVideoFormat.pixelFormat.name,
			mVideoFormat.colourFormatName, mVideoFormat.hdrMeta.transferFunction, mVideoFormat.imageSize);
		#endif
	}
	mFilter->OnVideoFormatLoaded(&mVideoFormat);

	ResizeMetrics(mVideoFormat.fps);

	mCapturedFrame.reset(mVideoFormat.imageSize);
}

void magewell_video_capture_pin::LogPixelFormatMatrix() const
{
	#ifndef NO_LOGGING
	for (int i = 0; i < bitDepthCount; ++i)
	{
		auto& formats = mPixelFormatMatrix[i];
		auto tmp = std::format("[RGB: {}, 4:2:0: {}, 4:2:2: {}, 4:4:4: {}]",
		                       formats[0].name, formats[3].name, formats[1].name, formats[2].name);
		auto depth = i == 0 ? "8" : i == 1 ? "10" : "12";
		LOG_INFO(mLogData.logger, "[{}] Pixel format mapping: {} bit {}", mLogData.prefix, depth, tmp);
	}
	#endif
}

magewell_video_capture_pin::~magewell_video_capture_pin()
{
	UnpinAll();
	CloseHandle(mNotifyEvent);
}

void magewell_video_capture_pin::PinForCapture(uint8_t* data, DWORD size)
{
	const auto existing = std::ranges::find_if(mPinnedBuffers, [data](const pinned_buffer& b) { return b.data == data; });
	if (existing != mPinnedBuffers.end())
	{
		if (existing->size >= size)
		{
			return;
		}
		Unpin(data);
	}
	const auto pinned = MWPinVideoBuffer(mFilter->GetChannelHandle(), data, size) == MW_SUCCEEDED;
	mPinnedBuffers.push_back({data, size, pinned});

	#ifndef NO_LOGGING
	if (pinned)
	{
		LOG_TRACE_L1(mLogData.logger, "[{}] Pinned {} bytes at {} ({} pinned buffers)", mLogData.prefix, size,
		             static_cast<void*>(data), mPinnedBuffers.size());
	}
	else
	{
		LOG_WARNING(mLogData.logger, "[{}] Unable to pin {} bytes at {}, the driver will lock it on every capture",
		            mLogData.prefix, size, static_cast<void*>(data));
	}
	#endif
}

bool magewell_video_capture_pin::IsPipelinedCapture() const
{
	return hasOnCardFrameStore(mFilter->GetDeviceType()) && mHasSignal
		&& (mVideoFormat.dvTunnel || mFrameWriterStrategy != STRAIGHT_THROUGH);
}

magewell_video_capture_pin::capture_target magewell_video_capture_pin::IntermediateTarget(int slot)
{
	capture_target t;
	t.cx = mVideoFormat.cx;
	t.cy = mVideoFormat.cy;
	t.dvTunnel = mVideoFormat.dvTunnel;
	if (t.dvTunnel)
	{
		// the tunnel is captured exactly as sent, i.e. RGB in and out so the card does no conversion
		DWORD imageSize;
		BGR24.GetImageDimensions(t.cx, t.cy, &t.stride, &imageSize);
		t.size = imageSize;
		t.fourcc = BGR24.fourcc;
		t.colourFormat = static_cast<MWCAP_VIDEO_COLOR_FORMAT>(mVideoSignal.signalStatus.colorFormat);
		t.quantisation = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(mVideoSignal.signalStatus.quantRange);
		t.saturation = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(mVideoSignal.signalStatus.satRange);
	}
	else
	{
		t.size = mVideoFormat.imageSize;
		t.stride = mVideoFormat.lineLength;
		t.fourcc = mVideoFormat.pixelFormat.fourcc;
		t.colourFormat = mVideoFormat.pixelFormat.GetBiCompression() == BI_RGB
			                 ? MWCAP_VIDEO_COLOR_FORMAT_RGB
			                 : static_cast<MWCAP_VIDEO_COLOR_FORMAT>(mVideoFormat.colourFormat);
		t.quantisation = static_cast<MWCAP_VIDEO_QUANTIZATION_RANGE>(mVideoFormat.quantisation);
		t.saturation = static_cast<MWCAP_VIDEO_SATURATION_RANGE>(mVideoFormat.saturation);
	}
	auto& buffer = mCaptureBuffers[slot];
	if (buffer.size() < t.size)
	{
		// growing may reallocate so it must not be pinned, this slot is never the one the card is copying into
		Unpin(buffer.data());
		buffer.resize(t.size);
	}
	t.buffer = buffer.data();
	PinForCapture(t.buffer, static_cast<DWORD>(buffer.size()));
	return t;
}

HRESULT magewell_video_capture_pin::StartCapture(HCHANNEL hChannel, int frameId, const capture_target& target)
{
	return MWCaptureVideoFrameToVirtualAddressEx(hChannel, frameId, target.buffer, target.size, target.stride, FALSE,
	                                             nullptr, target.fourcc, target.cx, target.cy, 0, 64, nullptr,
	                                             nullptr, 0, 100, 0, 100, 0, MWCAP_VIDEO_DEINTERLACE_BLEND,
	                                             MWCAP_VIDEO_ASPECT_RATIO_IGNORE, nullptr, nullptr,
	                                             mVideoFormat.aspectX, mVideoFormat.aspectY, target.colourFormat,
	                                             target.quantisation, target.saturation);
}

bool magewell_video_capture_pin::WaitForCapture(HCHANNEL hChannel, bool& mustExit)
{
	auto hr = MW_SUCCEEDED;
	auto completed = false;
	do
	{
		const DWORD dwRet = WaitForSingleObject(mCaptureEvent, 1000);
		if (dwRet != WAIT_OBJECT_0)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Unexpected capture event ({:#08x})", mLogData.prefix, dwRet);
			#endif
			if (dwRet == STATUS_TIMEOUT)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] Wait for frame has timed out", mLogData.prefix);
				#endif
				mustExit = true;
				return false;
			}
			if (CheckStreamState(nullptr) == STREAM_DISCARDING)
			{
				mustExit = true;
				return false;
			}
			continue;
		}
		hr = MWGetVideoCaptureStatus(hChannel, &mVideoSignal.captureStatus);
		#ifndef NO_LOGGING
		if (hr != MW_SUCCEEDED)
		{
			LOG_TRACE_L1(mLogData.logger, "[{}] MWGetVideoCaptureStatus failed ({})", mLogData.prefix,
			             static_cast<int>(hr));
		}
		#endif
		completed = mVideoSignal.captureStatus.bFrameCompleted;
	}
	while (hr == MW_SUCCEEDED && !completed);
	return completed;
}

bool magewell_video_capture_pin::StartPipelinedCapture(HCHANNEL hChannel, int frameId, const capture_target* mustMatch)
{
	const auto slot = mNextCaptureSlot;
	const auto target = IntermediateTarget(slot);
	if (mustMatch != nullptr && !target.sameFormat(*mustMatch))
	{
		// the format changed while the last frame was copied, start afresh on the next call
		return false;
	}
	int64_t now;
	GetReferenceTime(&now);
	if (const auto hr = StartCapture(hChannel, frameId, target); hr != MW_SUCCEEDED)
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] Unexpected failed call to MWCaptureVideoFrameToVirtualAddressEx ({})",
		            mLogData.prefix, static_cast<int>(hr));
		#endif
		return false;
	}
	mPendingCapture = {.active = true, .slot = slot, .frameId = frameId, .requestedAt = now, .target = target};
	mNextCaptureSlot = 1 - slot;
	return true;
}

bool magewell_video_capture_pin::GrabPipelined(HCHANNEL hChannel, IMediaSample* pms, bool& mustExit)
{
	if (!mPendingCapture.active)
	{
		// the frame now arriving, by index so it is known once captured
		int first = MWCAP_VIDEO_FRAME_ID_NEWEST_BUFFERING;
		if (MW_SUCCEEDED == MWGetVideoBufferInfo(hChannel, &mVideoSignal.bufferInfo))
		{
			first = mVideoSignal.bufferInfo.iNewestBuffering;
		}
		if (!StartPipelinedCapture(hChannel, first, nullptr))
		{
			mustExit = true;
			return false;
		}
	}
	if (!WaitForCapture(hChannel, mustExit))
	{
		mPendingCapture.active = false;
		return false;
	}
	const auto done = mPendingCapture;
	mPendingCapture.active = false;
	const int frame = done.frameId >= 0 ? done.frameId : mVideoSignal.captureStatus.iFrame;

	// request the next frame now so the card copies it while this one is processed; if it has not started
	// arriving yet the newest buffering frame is still this one, so ask for the next one instead
	int nextFrame = MWCAP_VIDEO_FRAME_ID_NEXT_BUFFERING;
	if (MW_SUCCEEDED == MWGetVideoBufferInfo(hChannel, &mVideoSignal.bufferInfo)
		&& mVideoSignal.bufferInfo.iNewestBuffering != frame)
	{
		nextFrame = mVideoSignal.bufferInfo.iNewestBuffering;
	}
	if (!StartPipelinedCapture(hChannel, nextFrame, &done.target))
	{
		// captured in a format that no longer applies
		return false;
	}

	int64_t now;
	GetReferenceTime(&now);
	mFrameTs.snap(done.requestedAt, READING);
	if (frame >= 0 && MW_SUCCEEDED == MWGetVideoFrameInfo(hChannel, frame, &mVideoSignal.frameInfo))
	{
		mFrameTs.snap(mVideoSignal.frameInfo.allFieldStartTimes[0], BUFFERING);
		mFrameTs.snap(mVideoSignal.frameInfo.allFieldBufferedTimes[0], BUFFERED);
	}
	else
	{
		// the frame is still good, only the card's timestamps for it are missing
		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] Can't get VideoFrameInfo ({})", mLogData.prefix, frame);
		#endif
		mFrameTs.snap(done.requestedAt, BUFFERING);
		mFrameTs.snap(now, BUFFERED);
	}
	mFrameTs.snap(now, READ);
	mFrameCounter++;

	if (done.target.dvTunnel)
	{
		WriteDvTunnelFrame(done.target.buffer, done.target.stride, done.target.size, false, pms);
	}
	else
	{
		video_sample_buffer buffer{
			.index = mFrameCounter,
			.data = done.target.buffer,
			.width = done.target.cx,
			.height = done.target.cy,
			.length = done.target.size
		};
		mFrameWriter->WriteTo(&buffer, pms);
	}
	return true;
}

void magewell_video_capture_pin::DrainPendingCapture()
{
	if (mPendingCapture.active)
	{
		bool ignored = false;
		WaitForCapture(mFilter->GetChannelHandle(), ignored);
		mPendingCapture.active = false;
	}
}

void magewell_video_capture_pin::Unpin(const uint8_t* data)
{
	const auto existing = std::ranges::find_if(mPinnedBuffers, [data](const pinned_buffer& b) { return b.data == data; });
	if (existing == mPinnedBuffers.end())
	{
		return;
	}
	if (existing->pinned)
	{
		MWUnpinVideoBuffer(mFilter->GetChannelHandle(), existing->data);
	}
	mPinnedBuffers.erase(existing);
}

void magewell_video_capture_pin::UnpinAll()
{
	#ifndef NO_LOGGING
	if (!mPinnedBuffers.empty())
	{
		LOG_TRACE_L1(mLogData.logger, "[{}] Unpinning {} buffers", mLogData.prefix, mPinnedBuffers.size());
	}
	#endif
	for (const auto& b : mPinnedBuffers)
	{
		if (b.pinned)
		{
			MWUnpinVideoBuffer(mFilter->GetChannelHandle(), b.data);
		}
	}
	mPinnedBuffers.clear();
	mPinnedAllocator = nullptr;
}

void magewell_video_capture_pin::OnBuffersReleasing()
{
	DrainPendingCapture();
	UnpinAll();
}

void magewell_video_capture_pin::DoThreadDestroy()
{
	if (mNotify)
	{
		MWUnregisterNotify(mFilter->GetChannelHandle(), mNotify);
	}
	StopCapture();
	if (mCaptureEvent)
	{
		CloseHandle(mCaptureEvent);
	}
}

void magewell_video_capture_pin::LoadFormat(video_format* videoFormat, video_signal* videoSignal,
                                            const usb_capture_formats* captureFormats)
{
	auto subsampling = RGB_444;
	auto bitDepth = 8;
	if (videoSignal->signalStatus.state == MWCAP_VIDEO_SIGNAL_LOCKED)
	{
		videoFormat->cx = videoSignal->signalStatus.cx;
		videoFormat->cy = videoSignal->signalStatus.cy;
		videoFormat->aspectX = videoSignal->signalStatus.nAspectX;
		videoFormat->aspectY = videoSignal->signalStatus.nAspectY;
		videoFormat->quantisation = static_cast<quantisation_range>(videoSignal->signalStatus.quantRange);
		videoFormat->saturation = static_cast<saturation_range>(videoSignal->signalStatus.satRange);
		videoFormat->fps = static_cast<double>(dshowTicksPerSecond) / videoSignal->signalStatus.dwFrameDuration;
		videoFormat->frameInterval = videoSignal->signalStatus.dwFrameDuration;
		videoFormat->colourFormat = static_cast<colour_format>(videoSignal->signalStatus.colorFormat);

		bitDepth = videoSignal->inputStatus.hdmiStatus.byBitDepth;
		subsampling = static_cast<pixel_encoding>(videoSignal->inputStatus.hdmiStatus.pixelEncoding);

		LoadHdrMeta(&videoFormat->hdrMeta, &videoSignal->hdrInfo);
	}
	else
	{
		// invalid/no signal is 720x480 RGB 4:4:4 image 
		videoFormat->cx = 720;
		videoFormat->cy = 480;
		videoFormat->quantisation = QUANTISATION_FULL;
		videoFormat->saturation = SATURATION_FULL;
		videoFormat->colourFormat = RGB;
	}

	auto pfIdx = bitDepth == 8 ? 0 : bitDepth == 10 ? 1 : 2;

	auto deviceType = mFilter->GetDeviceType();
	// Pro and Eco capture top down, USB RGB is bottom up
	videoFormat->bottomUpDib = !isUsb(deviceType);
	videoFormat->pixelFormat = mPixelFormatMatrix[pfIdx][subsampling];
	if (isPcie(deviceType) && videoSignal->signalStatus.state == MWCAP_VIDEO_SIGNAL_LOCKED)
	{
		// e.g. P210 at 2160p60 needs ~2GB/s which is more than a Gen2 x4 card can transfer
		const auto bandwidth = mFilter->GetCaptureBandwidth();
		const auto preferred = videoFormat->pixelFormat;
		// an Eco card may not capture every fallback
		videoFormat->pixelFormat = fitToBandwidth(preferred, videoFormat->cx, videoFormat->cy, videoFormat->fps,
		                                          bandwidth, mFilter->GetEcoFourccs());
		if (videoFormat->pixelFormat.GetBiCompression() != BI_RGB && videoFormat->colourFormat == RGB)
		{
			// an RGB signal captured as YCbCr (e.g. BGR10 to P010), the card converts it using this matrix and the
			// media type must describe the same one
			const auto tf = videoFormat->hdrMeta.transferFunction;
			videoFormat->colourFormat = tf == 15 || tf == 16 ? BT2020 : REC709;
		}
		#ifndef NO_LOGGING
		// LoadFormat runs on every signal check so only log when the decision changes
		std::string decision;
		if (videoFormat->pixelFormat.format != preferred.format)
		{
			decision = std::format("{}x{}@{:.3f} {} -> {}", videoFormat->cx, videoFormat->cy, videoFormat->fps,
			                       preferred.name, videoFormat->pixelFormat.name);
		}
		if (decision != mBandwidthDecision)
		{
			mBandwidthDecision = decision;
			if (!decision.empty())
			{
				LOG_WARNING(mLogData.logger,
				            "[{}] {} needs {:.0f}MB/s, more than the estimated {:.0f}MB/s the card can transfer on its PCIe link, capturing {} ({:.0f}MB/s) instead",
				            mLogData.prefix, preferred.name,
				            captureBytesPerSecond(preferred, videoFormat->cx, videoFormat->cy, videoFormat->fps) / 1e6,
				            bandwidth / 1e6, videoFormat->pixelFormat.name,
				            captureBytesPerSecond(videoFormat->pixelFormat, videoFormat->cx, videoFormat->cy,
				                                  videoFormat->fps) / 1e6);
			}
		}
		#endif
	}
	if (videoFormat->colourFormat == REC709)
	{
		videoFormat->colourFormatName = "REC709";
	}
	else if (videoFormat->colourFormat == BT2020)
	{
		videoFormat->colourFormatName = "BT2020";
	}
	else if (videoFormat->colourFormat == RGB)
	{
		videoFormat->colourFormatName = "RGB";
	}
	else
	{
		videoFormat->colourFormatName = "UNK";
	}

	if (mDvLocked)
	{
		if (IsDvTunnelCandidate())
		{
			// the card still captures BGR24, it is decoded to 12-bit IPT-PQ 4:2:2 in P210
			videoFormat->dvTunnel = true;
			videoFormat->dvCaptureFormat = BGR24;
			videoFormat->pixelFormat = P210;
			videoFormat->colourFormat = BT2020;
			videoFormat->colourFormatName = "DV";
			videoFormat->quantisation = mDvFullRange ? QUANTISATION_FULL : QUANTISATION_LIMITED;
			videoFormat->saturation = mDvFullRange ? SATURATION_FULL : SATURATION_LIMITED;
			videoFormat->hdrMeta = {};
			videoFormat->hdrMeta.transferFunction = 15;
		}
		else
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] DV tunnel unlocked, signal is no longer 8-bit RGB without HDR infoframe",
			            mLogData.prefix);
			#endif
			mDvLocked = false;
			mDvDecoder.reset();
		}
	}

	if (!videoFormat->dvTunnel && IsLldv())
	{
		// an ordinary YCbCr picture captured as is, only the colour description changes
		videoFormat->colourFormat = BT2020;
		videoFormat->colourFormatName = "LLDV";
		LoadLldvHdrMeta(&videoFormat->hdrMeta);
	}

	if (captureFormats->usb)
	{
		// what the card is asked to capture, the DV tunnel is decoded from BGR24
		const auto& captureFormat = videoFormat->dvTunnel ? videoFormat->dvCaptureFormat : videoFormat->pixelFormat;
		bool found = false;
		for (int i = 0; i < captureFormats->fourccs.byCount && !found; i++)
		{
			uint32_t adw_fourcc = captureFormats->fourccs.adwFOURCCs[i];
			if (adw_fourcc == captureFormat.fourcc)
			{
				found = true;
			}
		}
		if (!found)
		{
			#ifndef NO_LOGGING
			std::string tmp{"['"};
			for (int i = 0; i < captureFormats->fourccs.byCount; i++)
			{
				if (i != 0) tmp += "', '";
				uint32_t adw_fourcc = captureFormats->fourccs.adwFOURCCs[i];
				tmp += static_cast<char>(adw_fourcc & 0xFF);
				tmp += static_cast<char>(adw_fourcc >> 8 & 0xFF);
				tmp += static_cast<char>(adw_fourcc >> 16 & 0xFF);
				tmp += static_cast<char>(adw_fourcc >> 24 & 0xFF);
			}
			tmp += "']";

			LOG_ERROR(mLogData.logger,
			          "[{}] Supported format is {} but card is configured to use {}, video capture will fail",
			          mLogData.prefix, captureFormat.name, tmp);
			#endif
		}

		found = false;
		for (int i = 0; i < captureFormats->frameIntervals.byCount && !found; i++)
		{
			const auto configured = captureFormats->frameIntervals.adwIntervals[i];
			if (abs(configured - videoFormat->frameInterval) < 100)
			{
				// request exactly what the card advertises rather than the measured signal duration
				videoFormat->frameInterval = configured;
				found = true;
			}
		}
		if (!found)
		{
			auto requestedInterval = videoFormat->frameInterval;
			videoFormat->frameInterval = captureFormats->frameIntervals.adwIntervals[captureFormats->frameIntervals.
				byDefault];
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger,
			            "[{}] Requested frame interval {} is not configured, using default of {} instead",
			            mLogData.prefix, requestedInterval, videoFormat->frameInterval);
			#endif
		}
		// the card delivers frames at the interval requested, not the signal's rate, so the media type, the output
		// frame rate on the property page and the bandwidth used must all follow it
		if (videoFormat->frameInterval > 0)
		{
			videoFormat->fps = static_cast<double>(dshowTicksPerSecond) / videoFormat->frameInterval;
		}

		found = false;
		for (int i = 0; i < captureFormats->frameSizes.byCount && !found; i++)
		{
			if (captureFormats->frameSizes.aSizes[i].cx == videoFormat->cx && captureFormats->frameSizes.aSizes[i].cy ==
				videoFormat->cy)
			{
				found = true;
			}
		}
		if (!found)
		{
			auto requestedCx = videoFormat->cx;
			auto requestedCy = videoFormat->cy;
			videoFormat->cx = captureFormats->frameSizes.aSizes[captureFormats->frameSizes.byDefault].cx;
			videoFormat->cy = captureFormats->frameSizes.aSizes[captureFormats->frameSizes.byDefault].cy;

			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger,
			            "[{}] Requested frame dimension {}x{} is not configured, using default of {}x{} instead",
			            mLogData.prefix, requestedCx, requestedCy, videoFormat->cx, videoFormat->cy);
			#endif
		}
	}

	videoFormat->CalculateDimensions();
}

HRESULT magewell_video_capture_pin::LoadSignal(HCHANNEL* pChannel)
{
	auto hr = MWGetVideoSignalStatus(*pChannel, &mVideoSignal.signalStatus);
	auto retVal = S_OK;
	if (hr != MW_SUCCEEDED)
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] LoadSignal MWGetVideoSignalStatus failed", mLogData.prefix);
		#endif

		mVideoSignal.signalStatus.state = MWCAP_VIDEO_SIGNAL_NONE;

		retVal = S_FALSE;
	}
	hr = MWGetInputSpecificStatus(*pChannel, &mVideoSignal.inputStatus);
	if (hr != MW_SUCCEEDED)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] LoadSignal MWGetInputSpecificStatus failed", mLogData.prefix);
		#endif

		mVideoSignal.inputStatus.bValid = false;

		retVal = S_FALSE;
	}
	else if (!mVideoSignal.inputStatus.bValid)
	{
		retVal = S_FALSE;
	}

	if (retVal != S_OK)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger,
		          "[{}] LoadSignal MWGetInputSpecificStatus is invalid, will display no/unsupported signal image",
		          mLogData.prefix);
		#endif

		mVideoSignal.inputStatus.hdmiStatus.byBitDepth = 8;
		mVideoSignal.inputStatus.hdmiStatus.pixelEncoding = HDMI_ENCODING_RGB_444;
		mHasHdrInfoFrame = true;
		mVideoSignal.hdrInfo = {};
		mVideoSignal.aviInfo = {};
		mDolbyVsif = {};
	}
	else
	{
		DWORD tPdwValidFlag = 0;
		MWGetHDMIInfoFrameValidFlag(*pChannel, &tPdwValidFlag);
		HDMI_INFOFRAME_PACKET pkt;
		auto readPacket = false;
		if (tPdwValidFlag & MWCAP_HDMI_INFOFRAME_MASK_HDR)
		{
			if (MW_SUCCEEDED == MWGetHDMIInfoFramePacket(*pChannel, MWCAP_HDMI_INFOFRAME_ID_HDR, &pkt))
			{
				if (!mHasHdrInfoFrame)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] HDR Infoframe is present tf: {} to {}", mLogData.prefix,
					             mVideoSignal.hdrInfo.byEOTF,
					             pkt.hdrInfoFramePayload.byEOTF);
					#endif
					mHasHdrInfoFrame = true;
				}
				mVideoSignal.hdrInfo = pkt.hdrInfoFramePayload;
				readPacket = true;
			}
		}
		if (!readPacket)
		{
			if (mHasHdrInfoFrame)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] HDR Infoframe no longer present", mLogData.prefix);
				#endif
				mHasHdrInfoFrame = false;
			}
			mVideoSignal.hdrInfo = {};
		}

		readPacket = false;
		if (tPdwValidFlag & MWCAP_HDMI_INFOFRAME_MASK_AVI)
		{
			if (MW_SUCCEEDED == MWGetHDMIInfoFramePacket(*pChannel, MWCAP_HDMI_INFOFRAME_ID_AVI, &pkt))
			{
				mVideoSignal.aviInfo = pkt.aviInfoFramePayload;
				readPacket = true;
			}
		}
		if (!readPacket)
		{
			mVideoSignal.aviInfo = {};
		}

		LoadVsInfoFrame(*pChannel, tPdwValidFlag);
	}
	return S_OK;
}

void magewell_video_capture_pin::LoadVsInfoFrame(HCHANNEL hChannel, DWORD validFlags)
{
	// type, version, length then the payload, the checksum is left out so it is compared by content only
	std::vector<uint8_t> data;
	dv_tunnel::dolby_vsif vsif;
	HDMI_INFOFRAME_PACKET pkt;
	if (validFlags & MWCAP_HDMI_INFOFRAME_MASK_VS
		&& MW_SUCCEEDED == MWGetHDMIInfoFramePacket(hChannel, MWCAP_HDMI_INFOFRAME_ID_VS, &pkt))
	{
		const size_t length = std::min<size_t>(pkt.header.byLength, sizeof(pkt.abyPayload));
		// sources interleave empty (zero length) packets, these carry nothing so are treated as a missed read
		if (length > 3)
		{
			data = {pkt.header.byPacketType, pkt.header.byVersion, static_cast<uint8_t>(length)};
			data.insert(data.end(), pkt.abyPayload, pkt.abyPayload + length);
			auto& vs = pkt.vsInfoFramePayload;
			vsif = dv_tunnel::parse_dolby_vsif(vs.GetRegistrationId(), vs.abyVSData, length - 3);
		}
	}
	if (data.empty())
	{
		// the InfoFrame comes and goes between reads, only treat it as gone after several misses in a row so
		// neither the log nor the LLDV state flaps
		if (mVsInfoFrame.empty() || ++mVsMissedReads < vsMissedReadsBeforeClear)
		{
			return;
		}
	}
	mVsMissedReads = 0;
	if (data == mVsInfoFrame)
	{
		return;
	}
	#ifndef NO_LOGGING
	if (data.empty())
	{
		LOG_INFO(mLogData.logger, "[{}] Vendor specific InfoFrame no longer present", mLogData.prefix);
	}
	else
	{
		std::string hex;
		for (const auto b : data)
		{
			hex += std::format("{:02x}", b);
		}
		LOG_INFO(mLogData.logger,
		         "[{}] Vendor specific InfoFrame [dolby: {}, dv: {}, low latency: {}, backlight md: {}, eff max: {} ({:.0f} nits), aux: {}/{}/{}, data: {}]",
		         mLogData.prefix, vsif.present, vsif.dolbyVisionSignal, vsif.lowLatency,
		         vsif.backlightMetadataPresent, vsif.effectiveMaxPq, dv_tunnel::pq12_to_nits(vsif.effectiveMaxPq),
		         vsif.auxRunMode, vsif.auxVersion, vsif.auxDebug, hex);
	}
	#endif
	mVsInfoFrame = std::move(data);
	mDolbyVsif = vsif;
}

double magewell_video_capture_pin::LldvPeakNits() const
{
	// the VSIF carries the effective peak when backlight metadata is present, otherwise use the configured peak
	return mDolbyVsif.backlightMetadataPresent && mDolbyVsif.effectiveMaxPq > 0
		       ? dv_tunnel::pq12_to_nits(mDolbyVsif.effectiveMaxPq)
		       : mFilter->AssumedPeakNits();
}

bool magewell_video_capture_pin::IsLldv() const
{
	return mVideoSignal.signalStatus.state == MWCAP_VIDEO_SIGNAL_LOCKED
		&& mDolbyVsif.is_lldv()
		&& !mHasHdrInfoFrame;
}

void magewell_video_capture_pin::LoadLldvHdrMeta(hdr_meta* meta) const
{
	// LLDV is PQ in BT.2020 mapped by the source to the sink's target, there is no HDR InfoFrame so describe that
	// target
	loadAssumedPqMeta(meta, LldvPeakNits());
}

bool magewell_video_capture_pin::IsDvTunnelCandidate() const
{
	return !mDvRejected
		&& (mFilter->GetDeviceType() == MW_PRO
			|| (mFilter->GetDeviceType() == MW_ECO && EcoCanCaptureDvTunnel())
			|| UsbCanCaptureDvTunnel())
		&& mVideoSignal.signalStatus.state == MWCAP_VIDEO_SIGNAL_LOCKED
		&& mVideoSignal.inputStatus.hdmiStatus.byBitDepth == 8
		&& mVideoSignal.inputStatus.hdmiStatus.pixelEncoding == HDMI_ENCODING_RGB_444
		&& !mHasHdrInfoFrame
		&& (mVideoSignal.signalStatus.cx & 1) == 0;
}

bool magewell_video_capture_pin::EcoCanCaptureDvTunnel() const
{
	// empty if the card did not say which formats it captures
	const auto& fourccs = mFilter->GetEcoFourccs();
	return fourccs.empty() || std::ranges::find(fourccs, BGR24.fourcc) != fourccs.end();
}

bool magewell_video_capture_pin::UsbCanCaptureDvTunnel() const
{
	const auto& formats = mUsbCaptureFormats;
	if (!formats.usb)
	{
		return false;
	}
	bool bgr24 = false;
	for (int i = 0; i < formats.fourccs.byCount && !bgr24; i++)
	{
		bgr24 = formats.fourccs.adwFOURCCs[i] == BGR24.fourcc;
	}
	// any other size is scaled, which destroys the tunnel
	bool unscaled = false;
	for (int i = 0; i < formats.frameSizes.byCount && !unscaled; i++)
	{
		unscaled = formats.frameSizes.aSizes[i].cx == mVideoSignal.signalStatus.cx
			&& formats.frameSizes.aSizes[i].cy == mVideoSignal.signalStatus.cy;
	}
	return bgr24 && unscaled;
}

void magewell_video_capture_pin::ProbeDvTunnel(const uint8_t* frame, DWORD stride, bool bottomUp)
{
	const auto signedStride = static_cast<ptrdiff_t>(stride);
	const auto* top = bottomUp ? frame + (mVideoFormat.cy - 1) * signedStride : frame;
	mDvDecoder.process(top, bottomUp ? -signedStride : signedStride, mVideoFormat.cx, mVideoFormat.cy, mFrameCounter);
	if (mDvDecoder.locked())
	{
		mDvLocked = true;
		// time both store modes again, the format and so the memory traffic may have changed
		mUnpackStoreMode.reset();
		mDvOutputWidth = 0;
		if (mDvDecoder.active().valid)
		{
			mDvFullRange = mDvDecoder.active().fullRange();
		}
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] DV tunnel detected at frame {}, switching to P210 [metadata: {}, full range: {}]",
		            mLogData.prefix, mFrameCounter, mDvDecoder.active().valid, mDvFullRange);
		#endif
		// never show the packed pixels
		memset(const_cast<uint8_t*>(frame), 0, mVideoFormat.imageSize);
	}
}

void magewell_video_capture_pin::WriteDvTunnelFrame(const uint8_t* frame, DWORD stride, size_t length, bool bottomUp,
                                                    IMediaSample* pms)
{
	const auto cx = mVideoFormat.cx;
	const auto cy = mVideoFormat.cy;
	const auto signedStride = static_cast<ptrdiff_t>(stride);
	const auto* top = bottomUp ? frame + (cy - 1) * signedStride : frame;
	const auto srcStride = bottomUp ? -signedStride : signedStride;
	// e.g. no frame captured yet after the capture restarted
	const bool complete = length >= static_cast<size_t>(stride) * cy;
	if (complete)
	{
		mDvDecoder.process(top, srcStride, cx, cy, mFrameCounter);
		if (mDvDecoder.active().valid)
		{
			mDvFullRange = mDvDecoder.active().fullRange();
		}
	}
	#ifndef NO_LOGGING
	else
	{
		LOG_TRACE_L1(mLogData.logger, "[{}] DV tunnel frame {} incomplete ({} < {}), writing black", mLogData.prefix,
		             mFrameCounter, length, static_cast<size_t>(stride) * cy);
	}
	#endif

	// the renderer may ask for padding via the media type on the sample
	AM_MEDIA_TYPE* smt = nullptr;
	if (S_OK == pms->GetMediaType(&smt) && smt != nullptr)
	{
		if (smt->formattype == FORMAT_VideoInfo2 && smt->pbFormat != nullptr)
		{
			mDvOutputWidth = reinterpret_cast<VIDEOINFOHEADER2*>(smt->pbFormat)->bmiHeader.biWidth;
		}
		DeleteMediaType(smt);
	}
	const auto width = std::max(mDvOutputWidth, cx);
	const size_t dstStride = static_cast<size_t>(width) * 2;
	const size_t planeSize = dstStride * cy;
	BYTE* out;
	pms->GetPointer(&out);
	if (static_cast<size_t>(pms->GetSize()) < planeSize * 2)
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] DV tunnel sample too small ({} < {})", mLogData.prefix, pms->GetSize(),
		            planeSize * 2);
		#endif
		return;
	}
	if (complete && mDvDecoder.render())
	{
		if (!mUnpackWorkers)
		{
			// created on the capture thread so the workers can match its priority
			mUnpackWorkers = std::make_unique<row_workers>(unpackWorkerCount);
			mUnpackWorkers->set_priority(GetThreadPriority(GetCurrentThread()));
		}
		const bool streaming = mUnpackStoreMode.streaming();
		const auto unpackStart = std::chrono::steady_clock::now();
		mUnpackWorkers->run(static_cast<uint32_t>(cy), [&](uint32_t begin, uint32_t end)
		{
			dv_tunnel::unpack_bgr24_rows(top, srcStride, out, out + planeSize, dstStride, cx, begin, end, streaming);
		});
		if (!mUnpackStoreMode.decided())
		{
			mUnpackStoreMode.record(streaming, std::chrono::duration<double, std::micro>(
				                        std::chrono::steady_clock::now() - unpackStart).count());
			#ifndef NO_LOGGING
			if (mUnpackStoreMode.decided())
			{
				LOG_INFO(mLogData.logger, "[{}] DV unpack uses {} stores [regular: {:.2f}ms, streaming: {:.2f}ms]",
				         mLogData.prefix, mUnpackStoreMode.streaming() ? "streaming" : "regular",
				         mUnpackStoreMode.regular_mean() / 1000.0, mUnpackStoreMode.streaming_mean() / 1000.0);
			}
			#endif
		}
	}
	else
	{
		dv_tunnel::fill_black(out, out + planeSize, dstStride, cx, cy);
	}
	if (!mDvDecoder.locked())
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] DV tunnel ended at frame {}, switching back to RGB", mLogData.prefix,
		            mFrameCounter);
		#endif
		mDvLocked = false;
	}
	LogDvTunnelStats();
}

void magewell_video_capture_pin::AppendDvSideData(IMediaSample* pms)
{
	if (!mVideoFormat.dvTunnel || !mDvDecoder.render())
	{
		return;
	}
	dv_tunnel::append_side_data(pms, mDvDecoder.active(), *mDvSideData);
}

void magewell_video_capture_pin::PublishDvStatus()
{
	const auto state = mDvRejected
		                   ? DV_REJECTED
		                   : mVideoFormat.dvTunnel
		                   ? (mDvDecoder.render() ? DV_LOCKED : DV_NO_METADATA)
		                   : mHasSignal && IsLldv()
		                   ? DV_LLDV
		                   : mHasSignal && IsDvTunnelCandidate()
		                   ? DV_SEARCHING
		                   : DV_INACTIVE;
	// on any change of state and about once a second while locked
	const auto interval = static_cast<uint64_t>(std::max(1L, std::lround(mVideoFormat.fps)));
	const bool periodic = (state == DV_LOCKED || state == DV_NO_METADATA || state == DV_LLDV)
		&& mFrameCounter >= mDvStatusPublishedAt + interval;
	if (state == mDvPublishedState && !periodic)
	{
		return;
	}
	const auto& md = mDvDecoder.active();
	const auto& stats = mDvDecoder.stats();
	dv_status status{
		.state = state,
		.metadataValid = md.valid,
		.fullRange = md.fullRange(),
		.colourSpace = md.signalColorSpace,
		.sourceMinPq = md.sourceMinPq,
		.sourceMaxPq = md.sourceMaxPq,
		.hasL1 = md.hasL1,
		.l1MinPq = md.l1MinPq,
		.l1AvgPq = md.l1AvgPq,
		.l1MaxPq = md.l1MaxPq,
		.metadataBytes = stats.lastMetadataLength,
		.packets = stats.lastPacketCount,
		.frames = stats.frames,
		.rejectedFrames = stats.rejectedFrames,
		.crcFailedCopies = stats.crcFailedCopies,
		.recoveredPackets = stats.recoveredPackets
	};
	if (state == DV_LLDV)
	{
		status.fullRange = mVideoFormat.quantisation == QUANTISATION_FULL;
		status.lldvBitDepth = mVideoSignal.inputStatus.hdmiStatus.byBitDepth;
		status.lldvPixelEncoding = static_cast<pixel_encoding>(mVideoSignal.inputStatus.hdmiStatus.pixelEncoding);
		status.lldvBacklightMetadata = mDolbyVsif.backlightMetadataPresent;
		status.lldvEffectiveMaxPq = mDolbyVsif.effectiveMaxPq;
		status.lldvPeakNits = LldvPeakNits();
		status.lldvAuxRunMode = mDolbyVsif.auxRunMode;
		status.lldvAuxVersion = mDolbyVsif.auxVersion;
		status.lldvAuxDebug = mDolbyVsif.auxDebug;
	}
	mFilter->OnDvStatusUpdated(status);
	mDvPublishedState = state;
	mDvStatusPublishedAt = mFrameCounter;
}

void magewell_video_capture_pin::LogDvTunnelStats()
{
	#ifndef NO_LOGGING
	const auto& stats = mDvDecoder.stats();
	if (stats.frames < mDvStatsLoggedAt + 600)
	{
		return;
	}
	mDvStatsLoggedAt = stats.frames;
	const auto& md = mDvDecoder.active();
	LOG_INFO(mLogData.logger,
	         "[{}] DV tunnel [frames: {}, rejected: {}, no_md: {}, crc failed copies: {}, recovered: {}, md bytes: {}, packets: {}, valid: {}, full range: {}, colour space: {}, source pq: {}-{}, L1: {}/{}/{}, ext: {}]",
	         mLogData.prefix, stats.frames, stats.rejectedFrames, stats.noMetadataFrames, stats.crcFailedCopies,
	         stats.recoveredPackets, stats.lastMetadataLength, stats.lastPacketCount, md.valid, md.fullRange(),
	         md.signalColorSpace, md.sourceMinPq, md.sourceMaxPq, md.l1MinPq, md.l1AvgPq, md.l1MaxPq,
	         md.extensions.size());
	#endif
}

void magewell_video_capture_pin::LogDvEdidSupport(HCHANNEL hChannel) const
{
	#ifndef NO_LOGGING
	std::array<BYTE, 512> edid{};
	ULONG size = static_cast<ULONG>(edid.size());
	auto hr = MWGetEDID(hChannel, edid.data(), &size);
	if (hr != MW_SUCCEEDED)
	{
		size = 256;
		hr = MWGetEDID(hChannel, edid.data(), &size);
	}
	if (hr != MW_SUCCEEDED)
	{
		LOG_WARNING(mLogData.logger, "[{}] Unable to read the EDID to check for Dolby Vision support ({})",
		            mLogData.prefix, static_cast<int>(hr));
		return;
	}
	const auto dv = dv_tunnel::find_dolby_vision(edid.data(), std::min<size_t>(size, edid.size()));
	std::string payload;
	for (const auto b : dv.payload)
	{
		payload += std::format("{:02x}", b);
	}
	if (!dv.present)
	{
		LOG_WARNING(mLogData.logger,
		            "[{}] Card EDID ({} bytes) has no Dolby Vision block, a source connected directly will not send the DV RGB tunnel (ignore if an upstream device such as an HDFury presents its own EDID)",
		            mLogData.prefix, size);
	}
	else if (!dv.standard)
	{
		LOG_WARNING(mLogData.logger,
		            "[{}] Card EDID Dolby Vision block v{} only supports low latency DV, a source connected directly will send LLDV rather than the DV RGB tunnel (ignore if an upstream device such as an HDFury presents its own EDID) [payload: {}]",
		            mLogData.prefix, dv.version, payload);
	}
	else
	{
		LOG_INFO(mLogData.logger,
		         "[{}] Card EDID Dolby Vision block v{} supports the DV RGB tunnel [low latency: {}, 2160p60: {}, payload: {}]",
		         mLogData.prefix, dv.version, dv.lowLatency,
		         dv.supports2160p60Known ? (dv.supports2160p60 ? "yes" : "no") : "not signalled", payload);
	}
	#endif
}

void magewell_video_capture_pin::LogUsbProcessSettings(HCHANNEL hChannel) const
{
	#ifndef NO_LOGGING
	// the DV tunnel only survives if the card captures RGB unchanged, these are set in the Magewell USB Capture Utility
	MWCAP_VIDEO_PROCESS_SETTINGS settings{};
	const auto hr = MWGetVideoCaptureProcessSettings(hChannel, &settings);
	if (hr != MW_SUCCEEDED)
	{
		LOG_WARNING(mLogData.logger, "[{}] Unable to read the USB video process settings ({})", mLogData.prefix,
		            static_cast<int>(hr));
		return;
	}
	LOG_INFO(mLogData.logger,
	         "[{}] USB video process settings [colour format: {}, quantisation: {}, saturation: {}, switches: {:#x}, source: {},{} {},{}, aspect: {}:{}, low latency: {}, deinterlace: {}, aspect conversion: {}]",
	         mLogData.prefix, static_cast<int>(settings.colorFormat), static_cast<int>(settings.quantRange),
	         static_cast<int>(settings.satRange), settings.dwProcessSwitchs, settings.rectSource.left,
	         settings.rectSource.top, settings.rectSource.right, settings.rectSource.bottom, settings.nAspectX,
	         settings.nAspectY, settings.bLowLatency != 0, static_cast<int>(settings.deinterlaceMode),
	         static_cast<int>(settings.aspectRatioConvertMode));
	#endif
}

void magewell_video_capture_pin::LogEcoCaptureSettings(HCHANNEL hChannel) const
{
	#ifndef NO_LOGGING
	// the DV tunnel only survives if the card captures RGB unchanged
	MWCAP_VIDEO_ECO_CAPTURE_SETTINGS settings{};
	const auto hr = MWGetVideoEcoCaptureSettings(hChannel, &settings);
	if (hr != MW_SUCCEEDED)
	{
		LOG_WARNING(mLogData.logger, "[{}] Unable to read the Eco video capture settings ({})", mLogData.prefix,
		            static_cast<int>(hr));
		return;
	}
	LOG_INFO(mLogData.logger,
	         "[{}] Eco video capture settings [colour format: {}, quantisation: {}, saturation: {}, contrast: {}, brightness: {}, saturation adj: {}, hue: {}]",
	         mLogData.prefix, static_cast<int>(settings.colorFormat), static_cast<int>(settings.quantRange),
	         static_cast<int>(settings.satRange), settings.sContrast, settings.sBrightness, settings.sSaturation,
	         settings.sHue);
	#endif
}

void magewell_video_capture_pin::OnFrameWriterStrategyUpdated()
{
	switch (mFrameWriterStrategy)
	{
	case STRAIGHT_THROUGH:
		mFrameWriter = std::make_unique<straight_through>(mLogData, mVideoFormat.cx, mVideoFormat.cy,
		                                                  &mVideoFormat.pixelFormat);
		break;
	case ANY_RGB:
	case YUV2_YV16:
	case R210_BGR48:
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] Conversion strategy {} is not supported by mwcapture",
		          mLogData.prefix, to_string(mFrameWriterStrategy));
		#endif
		break;
	default:
		hdmi_video_capture_pin::OnFrameWriterStrategyUpdated();
	}
	// has to happen after signalledFormat has been updated
	if (!hasOnCardFrameStore(mFilter->GetDeviceType()) && !mFirst)
	{
		RestartCaptureSession();
	}
}

void magewell_video_capture_pin::OnChangeMediaType()
{
	video_capture_pin::OnChangeMediaType();

	mFilter->NotifyEvent(EC_VIDEO_SIZE_CHANGED, MAKELPARAM(mVideoFormat.cx, mVideoFormat.cy), 0);
}

void magewell_video_capture_pin::CaptureFrame(BYTE* pbFrame, int cbFrame, UINT64 u64TimeStamp, void* pParam)
{
	magewell_video_capture_pin* pin = static_cast<magewell_video_capture_pin*>(pParam);
	// u64TimeStamp for audio and video come from different underlying hardware sources so ignore it
	int64_t now;
	pin->GetReferenceTime(&now);

	if (cbFrame == 0)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L2(pin->mLogData.logger, "[{}] Ignoring zero length frame at {}", pin->mLogData.prefix, now);
		#endif

		return;
	}

	CAutoLock lck(&pin->mCaptureCritSec);

	if (static_cast<uint64_t>(cbFrame) > pin->mCapturedFrame.capacity)
	{
		#ifndef NO_LOGGING
		LOG_WARNING(pin->mLogData.logger, "[{}] Ignoring frame of {} bytes, capture buffer holds {}",
		            pin->mLogData.prefix, cbFrame, pin->mCapturedFrame.capacity);
		#endif
		return;
	}

	memcpy(pin->mCapturedFrame.data, pbFrame, cbFrame);
	pin->mCapturedFrame.length = cbFrame;

	pin->mFrameTs.snap(now, BUFFERING);

	if (!SetEvent(pin->mNotifyEvent))
	{
		auto err = GetLastError();
		#ifndef NO_LOGGING
		LOG_ERROR(pin->mLogData.logger, "[{}] Failed to notify on frame {:#08x}", pin->mLogData.prefix, err);
		#endif
	}
	else
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(pin->mLogData.logger, "[{}] Notifying frame at {} (sz: {}, u64: {})",
		             pin->mLogData.prefix, pin->mFrameTs.get(BUFFERING), cbFrame, u64TimeStamp);
		#endif
	}
}

// loops til we have a frame to process, dealing with any mediatype changes as we go and then grabs a buffer once it's time to go
HRESULT magewell_video_capture_pin::GetDeliveryBuffer(IMediaSample** ppSample, REFERENCE_TIME* pStartTime,
                                                      REFERENCE_TIME* pEndTime, DWORD dwFlags)
{
	auto hasFrame = false;
	auto retVal = S_FALSE;
	auto proDevice = hasOnCardFrameStore(mFilter->GetDeviceType());
	auto hChannel = mFilter->GetChannelHandle();
	int64_t now;

	while (!hasFrame)
	{
		if (CheckStreamState(nullptr) == STREAM_DISCARDING)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Stream is discarding", mLogData.prefix);
			#endif

			break;
		}
		if (IsStopped())
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Stream has not started, retry after backoff", mLogData.prefix);
			#endif

			BACKOFF;
			continue;
		}
		auto channel = mFilter->GetChannelHandle();
		auto hr = LoadSignal(&channel);
		auto hadSignal = mHasSignal == true;

		mHasSignal = true;

		if (FAILED(hr))
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Can't load signal", mLogData.prefix);
			#endif

			mHasSignal = false;
		}
		if (mVideoSignal.signalStatus.state != MWCAP_VIDEO_SIGNAL_LOCKED)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L2(mLogData.logger, "[{}] Signal is not locked ({})", mLogData.prefix,
			             static_cast<int>(mVideoSignal.signalStatus.state));
			#endif

			mHasSignal = false;
		}
		if (mVideoSignal.inputStatus.hdmiStatus.byBitDepth == 0)
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Reported bit depth is 0", mLogData.prefix);
			#endif

			mHasSignal = false;
		}

		video_format newVideoFormat;
		LoadFormat(&newVideoFormat, &mVideoSignal, &mUsbCaptureFormats);

		auto shouldResizeMetrics = newVideoFormat.frameInterval != mVideoFormat.frameInterval;

		auto onSignalResult = OnVideoSignal(newVideoFormat);

		if (FAILED(onSignalResult) && newVideoFormat.dvTunnel && !mVideoFormat.dvTunnel)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Renderer rejected P210 for the DV tunnel, DV decode disabled until restart",
			          mLogData.prefix);
			#endif
			mDvRejected = true;
			mDvLocked = false;
			mDvDecoder.reset();
		}

		if (onSignalResult != S_RECONNECTION_UNNECESSARY || (hadSignal && !mHasSignal))
		{
			mFilter->OnVideoSignalLoaded(&mVideoSignal);
		}

		if (FAILED(onSignalResult))
		{
			BACKOFF;
			continue;
		}

		if (shouldResizeMetrics)
		{
			ResizeMetrics(mVideoFormat.fps);
		}

		// grab next frame
		if (mFrameTs.get(WAITING) == 0LL)
		{
			GetReferenceTime(&now);
			mFrameTs.snap(now, WAITING);
		}
		DWORD dwRet = WaitForSingleObject(mNotifyEvent, 1000);

		// unknown, try again
		if (dwRet == WAIT_FAILED)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Wait for frame failed, retrying", mLogData.prefix);
			#endif
			continue;
		}

		if (dwRet == WAIT_OBJECT_0)
		{
			if (proDevice)
			{
				// wait til we see a BUFFERING notification
				auto hr = MWGetNotifyStatus(hChannel, mNotify, &mStatusBits);
				if (hr != MW_SUCCEEDED)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] MWGetNotifyStatus failed {}", mLogData.prefix,
					             static_cast<int>(hr));
					#endif

					mFrameTs.reset();
					BACKOFF;
					continue;
				}

				if (mStatusBits & MWCAP_NOTIFY_VIDEO_SIGNAL_CHANGE)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Video signal change, retry after backoff", mLogData.prefix);
					#endif

					mFrameTs.reset();
					BACKOFF;
					continue;
				}
				if (mStatusBits & MWCAP_NOTIFY_VIDEO_INPUT_SOURCE_CHANGE)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Video input source change, retry after backoff",
					             mLogData.prefix);
					#endif

					mFrameTs.reset();
					BACKOFF;
					continue;
				}

				if (mStatusBits & MWCAP_NOTIFY_VIDEO_FRAME_BUFFERING)
				{
					hasFrame = true;
				}

				if (!mHasSignal)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] No signal will be displayed ", mLogData.prefix);
					#endif

					hasFrame = true;
				}
			}
			else
			{
				// new frame is the only type of notification but only handle if frame length fits
				CAutoLock lck(&mCaptureCritSec);
				if (mVideoSignalChanged.exchange(false))
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Video signal change, reload signal", mLogData.prefix);
					#endif
				}
				else if (mVideoFormat.imageSize < mCapturedFrame.length)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger,
					             "[{}] Discarding frame larger than expected format size (vf: {}, cap: {}, reconnected: {:#08x})",
					             mLogData.prefix, mVideoFormat.imageSize, mCapturedFrame.length, onSignalResult);
					#endif
				}
				else
				{
					hasFrame = true;
				}
			}

			if (hasFrame)
			{
				GetReferenceTime(&now);
				mFrameTs.snap(now, WAIT_COMPLETE);
				retVal = video_capture_pin::GetDeliveryBuffer(ppSample, pStartTime, pEndTime, dwFlags);
				GetReferenceTime(&now);
				mFrameTs.snap(now, BUFFER_ALLOCATED);

				if (!SUCCEEDED(retVal))
				{
					hasFrame = false;
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger,
					            "[{}] Video frame buffered but unable to get delivery buffer, retry after backoff",
					            mLogData.prefix);
					#endif
				}
			}

			if (!hasFrame)
			{
				mFrameTs.reset();
				SHORT_BACKOFF;
			}
		}
		else
		{
			if (!mHasSignal && dwRet == STATUS_TIMEOUT)
			{
				mFrameTs.reset();

				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] Timeout and no signal, get delivery buffer for no signal image",
				             mLogData.prefix);
				#endif

				retVal = video_capture_pin::GetDeliveryBuffer(ppSample, pStartTime, pEndTime, dwFlags);

				if (!SUCCEEDED(retVal))
				{
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger, "[{}] Unable to get delivery buffer, retry after backoff",
					            mLogData.prefix);
					#endif
					SHORT_BACKOFF;
				}
				else
				{
					hasFrame = true;
				}
			}
			else if (dwRet == STATUS_TIMEOUT)
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] No frame arrived within timeout", mLogData.prefix);
				#endif
			}
			else
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger, "[{}] Wait for frame unexpected response ({:#08x})", mLogData.prefix,
				            dwRet);
				#endif
			}
		}
	}

	if (hasFrame && mFirst)
	{
		OnChangeMediaType();
	}

	return retVal;
}

HRESULT magewell_video_capture_pin::FillBuffer(IMediaSample* pms)
{
	video_frame_grabber vfg(this, mFilter->GetChannelHandle(), mFilter->GetDeviceType(), pms);
	auto retVal = vfg.grab();
	if (S_FALSE == HandleStreamStateChange(pms))
	{
		retVal = S_FALSE;
	}
	return retVal;
}

HRESULT magewell_video_capture_pin::OnThreadCreate()
{
	hdmi_video_capture_pin::OnThreadCreate();
	bool enabled;
	mFilter->IsHighThreadPriorityEnabled(&enabled);
	if (enabled)
	{
		BumpThreadPriority();
	}

	#ifndef NO_LOGGING
	CustomFrontend::preallocate();

	LOG_INFO(mLogData.logger, "[{}] magewell_video_capture_pin::OnThreadCreate", mLogData.prefix);
	#endif

	UpdateDisplayStatus();

	mRateSwitcher.InitIfNecessary();

	auto hChannel = mFilter->GetChannelHandle();
	LoadSignal(&hChannel);

	mFilter->OnVideoSignalLoaded(&mVideoSignal);

	LogDvEdidSupport(hChannel);
	auto deviceType = mFilter->GetDeviceType();
	if (isUsb(deviceType))
	{
		LogUsbProcessSettings(hChannel);
	}

	if (hasOnCardFrameStore(deviceType))
	{
		// start capture
		mCaptureEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		auto hr = MWStartVideoCapture(hChannel, mCaptureEvent);
		#ifndef NO_LOGGING
		if (hr != MW_SUCCEEDED)
		{
			LOG_ERROR(mLogData.logger, "[{}] Unable to MWStartVideoCapture", mLogData.prefix);
		}
		else
		{
			LOG_INFO(mLogData.logger, "[{}] MWStartVideoCapture started", mLogData.prefix);
		}
		#endif

		// register for signal change events & video buffering 
		mNotify = MWRegisterNotify(hChannel, mNotifyEvent,
		                           MWCAP_NOTIFY_VIDEO_SIGNAL_CHANGE |
		                           MWCAP_NOTIFY_VIDEO_FRAME_BUFFERING |
		                           MWCAP_NOTIFY_VIDEO_INPUT_SOURCE_CHANGE);
		if (!mNotify)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Unable to MWRegistryNotify", mLogData.prefix);
			#endif

			// TODO throw
		}
	}
	else
	{
		RestartCaptureSession();
	}
	return NOERROR;
}

void magewell_video_capture_pin::StopCapture()
{
	if (hasOnCardFrameStore(mFilter->GetDeviceType()))
	{
		MWStopVideoCapture(mFilter->GetChannelHandle());
		// stopping ends any capture in flight
		mPendingCapture.active = false;
		// as per the SDK example, after the capture stops and before the allocator decommits on Inactive
		UnpinAll();
	}
	else if (mVideoCapture)
	{
		mVideoCapture.reset();
	}
}
