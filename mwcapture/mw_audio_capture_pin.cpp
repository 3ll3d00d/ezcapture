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

#include "mw_audio_capture_pin.h"

#include <format>

#define S_PARTIAL_DATABURST    ((HRESULT)2L)
#define S_POSSIBLE_BITSTREAM    ((HRESULT)3L)
#define S_NO_CHANNELS    ((HRESULT)2L)

constexpr auto bitstreamDetectionWindowSecs = 0.075;
constexpr auto bitstreamDetectionRetryAfter = 1.0 / bitstreamDetectionWindowSecs;
constexpr auto bitstreamBufferSize = 6144;

magewell_audio_capture_pin::audio_capture::audio_capture(magewell_audio_capture_pin* pin, HCHANNEL hChannel) :
	pin(pin),
	mLogData(pin->mLogData)
{
	#ifndef NO_LOGGING
	int64_t now;
	pin->GetReferenceTime(&now);

	LOG_INFO(mLogData.logger, "[{}] MWCreateAudioCapture {} Hz {} bits {} channels at {}", mLogData.prefix,
	         pin->mAudioFormat.fs, pin->mAudioFormat.bitDepth, pin->mAudioFormat.inputChannelCount, now);
	#endif

	mEvent = MWCreateAudioCapture(hChannel, MWCAP_AUDIO_CAPTURE_NODE_EMBEDDED_CAPTURE, pin->mAudioFormat.fs,
	                              pin->mAudioFormat.bitDepth, pin->mAudioFormat.inputChannelCount, CaptureFrame, pin);
	if (mEvent == nullptr)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] MWCreateAudioCapture failed {} Hz {} bits {} channels", mLogData.prefix,
		          pin->mAudioFormat.fs, pin->mAudioFormat.bitDepth, pin->mAudioFormat.inputChannelCount);
		#endif
	}
}

magewell_audio_capture_pin::audio_capture::~audio_capture()
{
	if (mEvent != nullptr)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] AudioCapture", mLogData.prefix);
		#endif

		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] Ready to MWDestoryAudioCapture", mLogData.prefix);
		#endif

		const auto hr = MWDestoryAudioCapture(mEvent);
		mEvent = nullptr;

		#ifndef NO_LOGGING
		if (MW_SUCCEEDED == hr)
		{
			LOG_TRACE_L3(mLogData.logger, "[{}] MWDestoryAudioCapture complete", mLogData.prefix);
		}
		else
		{
			LOG_WARNING(mLogData.logger, "[{}] MWDestoryAudioCapture failed", mLogData.prefix);
		}
		#endif
	}
}

//////////////////////////////////////////////////////////////////////////
// magewell_audio_capture_pin
//////////////////////////////////////////////////////////////////////////
magewell_audio_capture_pin::magewell_audio_capture_pin(HRESULT* phr, magewell_capture_filter* pParent, bool pPreview) :
	hdmi_audio_capture_pin(
		phr,
		pParent,
		pPreview ? "AudioPreview" : "AudioCapture",
		pPreview ? L"AudioPreview" : L"AudioCapture",
		pPreview ? "AudioPreview" : "AudioCapture",
		pParent->GetDeviceType()
	),
	mNotify(nullptr),
	mCaptureEvent(nullptr),
	mNotifyEvent(CreateEvent(nullptr, FALSE, FALSE, nullptr)),
	// initialise to a reasonable default size that is not wastefully large but also is unlikely to need to be expanded very often
	mParser(bitstreamBufferSize)
{
	mCapturedFrame.data = new uint8_t[maxFrameLengthInBytes];
	mCapturedFrame.length = maxFrameLengthInBytes;

	DWORD dwInputCount = 0;
	auto hChannel = pParent->GetChannelHandle();
	auto hr = MWGetAudioInputSourceArray(hChannel, nullptr, &dwInputCount);
	if (hr != MW_SUCCEEDED)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] MWGetAudioInputSourceArray", mLogData.prefix);
		#endif
	}

	if (dwInputCount == 0)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] No audio signal detected", mLogData.prefix);
		#endif
	}
	else
	{
		auto hr = LoadSignal(&hChannel);
		mFilter->OnAudioSignalLoaded(&mAudioSignal);
		if (hr == S_OK)
		{
			LoadFormat(&mAudioFormat, &mAudioSignal);
			mFilter->OnAudioFormatLoaded(&mAudioFormat);
		}
		else
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Unable to load audio signal", mLogData.prefix);
			#endif
			PublishStatusNote(LostSignalReason());
		}
	}

	#ifndef NO_LOGGING
	LOG_WARNING(mLogData.logger, "[{}] Audio Status Fs: {} Bits: {} Channels: {} Codec: {}", mLogData.prefix,
	            mAudioFormat.fs,
	            mAudioFormat.bitDepth, mAudioFormat.outputChannelCount, codecNames[mAudioFormat.codec]);
	#endif

	#if defined RECORD_ENCODED || defined RECORD_RAW
	time_t timeNow = time(nullptr);
	struct tm* tmLocal;
	tmLocal = localtime(&timeNow);

	#ifdef RECORD_ENCODED
	strcpy_s(mEncodedInFileName, std::filesystem::temp_directory_path().string().c_str());
	CHAR encodedInFileName[128];
	sprintf_s(encodedInFileName, "\\%s-%d-%02d-%02d-%02d-%02d-%02d.encin",
		pPreview ? "audio_prev" : "audio_cap", tmLocal->tm_year + 1900, tmLocal->tm_mon + 1, tmLocal->tm_mday, tmLocal->tm_hour, tmLocal->tm_min, tmLocal->tm_sec);
	strcat_s(mEncodedInFileName, encodedInFileName);

	if (fopen_s(&mEncodedInFile, mEncodedInFileName, "wb") != 0)
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to open {}", mLogData.prefix, mEncodedInFileName);
	}

	strcpy_s(mEncodedOutFileName, std::filesystem::temp_directory_path().string().c_str());
	CHAR encodedOutFileName[128];
	sprintf_s(encodedOutFileName, "\\%s-%d-%02d-%02d-%02d-%02d-%02d.encout",
		pPreview ? "audio_prev" : "audio_cap", tmLocal->tm_year + 1900, tmLocal->tm_mon + 1, tmLocal->tm_mday, tmLocal->tm_hour, tmLocal->tm_min, tmLocal->tm_sec);
	strcat_s(mEncodedOutFileName, encodedOutFileName);

	if (fopen_s(&mEncodedOutFile, mEncodedOutFileName, "wb") != 0)
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to open {}", mLogData.prefix, mEncodedOutFileName);
	}
	#endif

	#ifdef RECORD_RAW
	strcpy_s(mRawFileName, std::filesystem::temp_directory_path().string().c_str());
	CHAR rawFileName[128];
	sprintf_s(rawFileName, "\\%s-%d-%02d-%02d-%02d-%02d-%02d.raw",
		pPreview ? "audio_prev" : "audio_cap", tmLocal->tm_year + 1900, tmLocal->tm_mon + 1, tmLocal->tm_mday, tmLocal->tm_hour, tmLocal->tm_min, tmLocal->tm_sec);
	strcat_s(mRawFileName, rawFileName);

	if (fopen_s(&mRawFile, mRawFileName, "wb") != 0)
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to open {}", mLogData.prefix, mRawFileName);
	}
	#endif

	#endif
}

magewell_audio_capture_pin::~magewell_audio_capture_pin()
{
	CloseHandle(mNotifyEvent);
	#ifdef RECORD_ENCODED
	if (0 != fclose(mEncodedInFile))
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to close {}", mLogData.prefix, mEncodedInFileName);
	}
	if (0 != fclose(mEncodedOutFile))
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to close {}", mLogData.prefix, mEncodedOutFileName);
	}
	#endif

	#ifdef RECORD_RAW
	if (0 != fclose(mRawFile))
	{
		LOG_WARNING(mLogData.logger, "[{}] Failed to close {}", mLogData.prefix, mRawFileName);
	}
	#endif
}

HRESULT magewell_audio_capture_pin::OnThreadCreate()
{
	hdmi_audio_capture_pin::OnThreadCreate();
	bool enabled;
	mFilter->IsHighThreadPriorityEnabled(&enabled);
	if (enabled)
	{
		BumpThreadPriority();
	}

	#ifndef NO_LOGGING
	CustomFrontend::preallocate();

	LOG_INFO(mLogData.logger, "[{}] magewell_audio_capture_pin::OnThreadCreate", mLogData.prefix);
	#endif

	memset(mCompressedBuffer, 0, sizeof(mCompressedBuffer));
	mLostSince = 0;
	// the player or the audio device may have changed
	mRefusedLayout = SPEAKERS_7_1;
	ResetHbr();

	auto hChannel = mFilter->GetChannelHandle();
	LoadSignal(&hChannel);
	mFilter->OnAudioSignalLoaded(&mAudioSignal);

	if (usesProAudio(mFilter->GetDeviceType()))
	{
		mMayHaveQueuedFrames = false;
		mLastFrameTimestamp = 0;

		if (MWStartAudioCapture(hChannel) != MW_SUCCEEDED)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] magewell_audio_capture_pin::OnThreadCreate Unable to MWStartAudioCapture",
			          mLogData.prefix);
			#endif
		}

		// register for signal change events & audio buffered
		mNotify = MWRegisterNotify(hChannel, mNotifyEvent,
		                           MWCAP_NOTIFY_AUDIO_INPUT_SOURCE_CHANGE | MWCAP_NOTIFY_AUDIO_SIGNAL_CHANGE |
		                           MWCAP_NOTIFY_AUDIO_FRAME_BUFFERED);
		if (!mNotify)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] magewell_audio_capture_pin::OnThreadCreate Unable to MWRegistryNotify",
			          mLogData.prefix);
			#endif
		}
	}
	else
	{
		mAudioCapture = std::make_unique<audio_capture>(this, mFilter->GetChannelHandle());
	}
	return NOERROR;
}

void magewell_audio_capture_pin::DoThreadDestroy()
{
	if (mNotify)
	{
		MWUnregisterNotify(mFilter->GetChannelHandle(), mNotify);
	}
	StopCapture();
	PublishHbrState(mHbrStatus.Reset());
	if (mCaptureEvent)
	{
		CloseHandle(mCaptureEvent);
	}
}

HRESULT magewell_audio_capture_pin::LoadSignal(HCHANNEL* hChannel)
{
	auto hr = MWGetAudioSignalStatus(*hChannel, &mAudioSignal.signalStatus);
	if (MW_SUCCEEDED != hr)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] LoadSignal MWGetAudioSignalStatus", mLogData.prefix);
		#endif
		mNoChannels = false;
		mAudioSignal.signalStatus = {};
		return S_FALSE;
	}
	mNoChannels = mAudioSignal.signalStatus.wChannelValid == 0;

	MWCAP_INPUT_SPECIFIC_STATUS status;
	hr = MWGetInputSpecificStatus(*hChannel, &status);
	if (hr == MW_SUCCEEDED)
	{
		DWORD tPdwValidFlag = 0;
		if (!status.bValid)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] MWGetInputSpecificStatus is invalid", mLogData.prefix);
			#endif
		}
		else if (status.dwVideoInputType != MWCAP_VIDEO_INPUT_TYPE_HDMI)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Video input type is not HDMI {}", mLogData.prefix,
			          status.dwVideoInputType);
			#endif
		}
		else
		{
			if (MW_SUCCEEDED != MWGetHDMIInfoFrameValidFlag(*hChannel, &tPdwValidFlag))
			{
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] Unable to detect HDMI InfoFrame", mLogData.prefix);
				#endif
			}
			else if (tPdwValidFlag & MWCAP_HDMI_INFOFRAME_MASK_AUDIO)
			{
				HDMI_INFOFRAME_PACKET pkt;
				MWGetHDMIInfoFramePacket(*hChannel, MWCAP_HDMI_INFOFRAME_ID_AUDIO, &pkt);
				mAudioSignal.audioInfo = pkt.audioInfoFramePayload;
			}
			else
			{
				mAudioSignal.audioInfo = {};
				#ifndef NO_LOGGING
				LOG_TRACE_L1(mLogData.logger, "[{}] No HDMI Audio infoframe detected", mLogData.prefix);
				#endif
				return S_FALSE;
			}
		}
	}
	else
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "[{}] LoadSignal MWGetInputSpecificStatus", mLogData.prefix);
		#endif
		return S_FALSE;
	}

	if (mAudioSignal.signalStatus.wChannelValid == 0)
	{
		auto& st = mAudioSignal.signalStatus;
		const auto& ai = mAudioSignal.audioInfo;

		#ifndef NO_LOGGING
		// log the full status whenever it changes, to show what the driver reports for e.g. HDMI HBR audio
		if (!mNoChannelsLogged || memcmp(&mNoChannelsStatus, &st, sizeof(st)) != 0
			|| memcmp(&mNoChannelsInfo, &ai, sizeof(ai)) != 0)
		{
			mNoChannelsLogged = true;
			mNoChannelsStatus = st;
			mNoChannelsInfo = ai;
			std::string channelStatus;
			for (auto b : st.channelStatus.abyData)
			{
				char hex[4];
				sprintf_s(hex, "%02x ", b);
				channelStatus += hex;
			}
			LOG_WARNING(mLogData.logger,
			            "[{}] No valid audio channels: lpcm {} bits {} fs {} channelStatusValid {} channelStatus [{}] "
			            "infoframe codingType {} channels {} sampleSize {} sampleFreq {} codingExt {} allocation {:#04x}",
			            mLogData.prefix, static_cast<int>(st.bLPCM), static_cast<int>(st.cBitsPerSample),
			            st.dwSampleRate, static_cast<int>(st.bChannelStatusValid), channelStatus,
			            static_cast<int>(ai.byAudioCodingType), static_cast<int>(ai.byChannelCount) + 1,
			            static_cast<int>(ai.bySampleSize), static_cast<int>(ai.bySampleFrequency),
			            static_cast<int>(ai.byAudioCodingExtensionType), static_cast<int>(ai.byChannelAllocation));
		}
		#endif

		// Experimental: an audio infoframe is present but the driver reports no valid channels. This is what it shows for HDMI HBR audio (8 channels at 192 kHz, e.g. Dolby MAT from an
		// Apple TV). Assume 8 channels of 16-bit IEC 61937 data so the bitstream probe gets to see it. Before this,
		// the state delivered no audio at all.
		// IEC 60958-3 signals HBR as 768 kHz in the channel status, which is 4 lines of 192 kHz carried as 8 channels.
		// The SDK never clears bLPCM for a bitstream (hence the bitstream probe) so debug builds capture regardless,
		// the probe and the raw recording then show what the frames hold.
		#ifdef _DEBUG
		constexpr bool captureWithoutValidChannels = true;
		#else
		constexpr bool captureWithoutValidChannels = false;
		#endif
		if (captureWithoutValidChannels || !st.bLPCM || st.dwSampleRate == 768000)
		{
			st.wChannelValid = 0x0F;
			// IEC 61937 words are 16 bits whatever bit depth the driver reports
			st.cBitsPerSample = 16;
			if (st.dwSampleRate == 0 || st.dwSampleRate == 768000) st.dwSampleRate = 192000;
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Assuming HBR, 8 channels {} bits {} Hz", mLogData.prefix,
			             static_cast<int>(st.cBitsPerSample), st.dwSampleRate);
			#endif
			return S_OK;
		}

		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] No valid audio channels detected {}", mLogData.prefix,
		             mAudioSignal.signalStatus.wChannelValid);
		#endif
		return S_NO_CHANNELS;
	}
	return S_OK;
}

void magewell_audio_capture_pin::CaptureFrame(const BYTE* pbFrame, int cbFrame, UINT64 u64TimeStamp, void* pParam)
{
	magewell_audio_capture_pin* pin = static_cast<magewell_audio_capture_pin*>(pParam);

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

HRESULT magewell_audio_capture_pin::DoChangeMediaType(const CMediaType* pmt, const audio_format* newAudioFormat)
{
	#ifndef NO_LOGGING
	LOG_WARNING(mLogData.logger, "[{}] Proposing new audio format Fs: {} Bits: {} Channels: {} Codec: {}",
	            mLogData.prefix,
	            newAudioFormat->fs, newAudioFormat->bitDepth, newAudioFormat->outputChannelCount,
	            codecNames[newAudioFormat->codec]);
	#endif
	long newSize = GetSamplesPerFrame(*newAudioFormat) * newAudioFormat->bitDepthInBytes * newAudioFormat->outputChannelCount;
	if (newAudioFormat->codec != PCM)
	{
		newSize = compressedAudioBufferSize(newAudioFormat->codec, newAudioFormat->dataBurstSize);
	}
	long oldSize = GetSamplesPerFrame(mAudioFormat) * mAudioFormat.bitDepthInBytes * mAudioFormat.outputChannelCount;
	if (mAudioFormat.codec != PCM)
	{
		oldSize = compressedAudioBufferSize(mAudioFormat.codec, mAudioFormat.dataBurstSize);
	}
	auto shouldRenegotiateOnQueryAccept = newSize != oldSize || mAudioFormat.codec != newAudioFormat->codec;
	auto retVal = RenegotiateMediaType(pmt, newSize, shouldRenegotiateOnQueryAccept);
	if (retVal == S_OK)
	{
		mAudioFormat = *newAudioFormat;
		if (!usesProAudio(mFilter->GetDeviceType()))
		{
			mAudioCapture = std::make_unique<audio_capture>(this, mFilter->GetChannelHandle());
		}
	}
	return retVal;
}

// loops til we have a frame to process, dealing with any mediatype changes as we go and then grabs a buffer once it's time to go
HRESULT magewell_audio_capture_pin::GetDeliveryBuffer(IMediaSample** ppSample, REFERENCE_TIME* pStartTime,
                                                      REFERENCE_TIME* pEndTime, DWORD dwFlags)
{
	auto hChannel = mFilter->GetChannelHandle();
	auto proDevice = usesProAudio(mFilter->GetDeviceType());
	auto hasFrame = false;
	auto retVal = S_FALSE;
	int64_t now;
	// keep going til we have a frame to process
	while (!hasFrame)
	{
		auto frameCopied = false;
		if (CheckStreamState(nullptr) == STREAM_DISCARDING)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Stream is discarding", mLogData.prefix);
			#endif

			mSinceCodecChange = 0;
			ResetHbr();
			break;
		}

		if (IsStopped())
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Stream has not started, retry after backoff", mLogData.prefix);
			#endif

			mSinceCodecChange = 0;
			mLostSince = 0;
			ResetHbr();
			PublishHbrState(mHbrStatus.Reset());
			BACKOFF;
			continue;
		}

		auto sigLoaded = LoadSignal(&hChannel);
		if (proDevice)
		{
			if (mNoChannels)
			{
				PublishHbrState(mHbrStatus.OnNoChannels(GetTickCount64()));
			}
			else if (S_OK != sigLoaded || mAudioSignal.signalStatus.cBitsPerSample == 0)
			{
				PublishHbrState(mHbrStatus.OnOther(GetTickCount64()));
			}
		}

		if (S_OK != sigLoaded)
		{
			OnAudioLost(LostSignalReason());
			ResetHbr();

			mSinceCodecChange = 0;
			BACKOFF;
			continue;
		}
		if (mAudioSignal.signalStatus.cBitsPerSample == 0)
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Reported bit depth is 0, retry after backoff", mLogData.prefix);
			#endif

			OnAudioLost(LostSignalReason());

			mSinceCodecChange = 0;
			BACKOFF;
			continue;
		}
		if (mAudioSignal.audioInfo.byChannelAllocation > 0x31)
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Reported channel allocation is {}, retry after backoff", mLogData.prefix,
			            mAudioSignal.audioInfo.byChannelAllocation);
			#endif

			OnAudioLost("Bad channel allocation");

			mSinceCodecChange = 0;
			BACKOFF;
			continue;
		}

		audio_format newAudioFormat(mAudioFormat);
		LoadFormat(&newAudioFormat, &mAudioSignal);

		if (newAudioFormat.outputChannelCount == 0)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] No output channels in signal, retry after backoff", mLogData.prefix);
			#endif

			OnAudioLost(LostSignalReason());

			mSinceLast = 0;
			mSinceCodecChange = 0;

			BACKOFF;
			continue;
		}

		// grab next frame
		if (mFrameTs.get(WAITING) == 0LL)
		{
			GetReferenceTime(&now);
			mFrameTs.snap(now, WAITING);
		}
		// Notifications that arrive close together are merged into one, so reading one frame per notification falls
		// behind for good and eventually overflows the driver's queue. After each frame, try for another before waiting.
		const auto checkQueue = proDevice && mMayHaveQueuedFrames;
		DWORD dwRet = WaitForSingleObject(mNotifyEvent, checkQueue ? 0 : 1000);
		const auto notified = dwRet == WAIT_OBJECT_0;

		// unknown, try again
		if (dwRet == WAIT_FAILED)
		{
			#ifndef NO_LOGGING
			LOG_TRACE_L1(mLogData.logger, "[{}] Wait for frame failed, retrying", mLogData.prefix);
			#endif
			continue;
		}

		if (dwRet == WAIT_TIMEOUT && !checkQueue)
		{
			OnAudioLost("No audio frames");
			if (proDevice && !mNoChannels)
			{
				PublishHbrState(mHbrStatus.OnOther(GetTickCount64()));
			}
		}

		if (notified || checkQueue)
		{
			if (mDetectedCodec != PCM)
			{
				newAudioFormat.codec = mDetectedCodec;
			}

			if (proDevice)
			{
				// TODO magewell SDK bug means audio is always reported as PCM, until fixed allow 6 frames of audio to pass through before declaring it definitely PCM
				// 12 frames is 7680 bytes of 2 channel audio & 30720 of 8 channel which should be more than enough to be sure
				mBitstreamDetectionWindowLength = std::lround(
					bitstreamDetectionWindowSecs / (static_cast<double>(MWCAP_AUDIO_SAMPLES_PER_FRAME) / newAudioFormat.
						fs));

				mStatusBits = 0;
				auto hr = MW_SUCCEEDED;
				if (notified)
				{
					hr = MWGetNotifyStatus(hChannel, mNotify, &mStatusBits);
				}
				if (mStatusBits & MWCAP_NOTIFY_AUDIO_SIGNAL_CHANGE)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Audio signal change, retry after backoff", mLogData.prefix);
					#endif

					if (mSinceCodecChange > 0)
						mFilter->OnAudioSignalLoaded(&mAudioSignal);

					mSinceLast = 0;
					mSinceCodecChange = 0;
					mFrameTs.reset();
					ResetHbr();

					BACKOFF;
					continue;
				}

				if (mStatusBits & MWCAP_NOTIFY_AUDIO_INPUT_SOURCE_CHANGE)
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Audio input source change, retry after backoff",
					             mLogData.prefix);
					#endif

					if (mSinceCodecChange > 0)
						mFilter->OnAudioSignalLoaded(&mAudioSignal);

					mSinceLast = 0;
					mSinceCodecChange = 0;
					mFrameTs.reset();
					ResetHbr();

					BACKOFF;
					continue;
				}

				const auto frameNotified = (mStatusBits & MWCAP_NOTIFY_AUDIO_FRAME_BUFFERED) != 0;
				if (frameNotified || checkQueue)
				{
					GetReferenceTime(&now);
					mFrameTs.snap(now, WAIT_COMPLETE);

					hr = MWCaptureAudioFrame(hChannel, &mAudioSignal.frameInfo);
					// without a notification, only accept a frame that is newer than the last one
					const auto isNewFrame = frameNotified || mAudioSignal.frameInfo.llTimestamp > mLastFrameTimestamp;
					if (MW_SUCCEEDED == hr && isNewFrame)
					{
						frameCopied = true;
						mMayHaveQueuedFrames = true;
						mLastFrameTimestamp = mAudioSignal.frameInfo.llTimestamp;
						mPreviousFrameTime = mCurrentFrameTime;
						mFrameTs.snap(mAudioSignal.frameInfo.llTimestamp, BUFFERING);
						mCurrentFrameTime = mFrameTs.get(BUFFERING);

						#ifndef NO_LOGGING
						LOG_TRACE_L3(mLogData.logger, "[{}] Audio frame buffered and captured at {}", mLogData.prefix,
						             mCurrentFrameTime);
						#endif

						GetReferenceTime(&now);
						mFrameTs.snap(now, READING);

						memcpy(mFrameBuffer, mAudioSignal.frameInfo.adwSamples, maxFrameLengthInBytes);

						#ifndef NO_LOGGING
						ReportFrame(frameNotified);
						#endif

						GetReferenceTime(&now);
						mFrameTs.snap(now, READ);
					}
					else if (checkQueue)
					{
						// the queue is empty, which is the normal case, so go back to waiting for a notification
						mMayHaveQueuedFrames = false;
						continue;
					}
					else
					{
						// NB: evidence suggests this is harmless but logging for clarity
						if (mParser.BurstSize() > 0)
						{
							#ifndef NO_LOGGING
							LOG_WARNING(mLogData.logger,
							            "[{}] Audio frame buffered but capture failed ({}), possible packet corruption after {} bytes",
							            mLogData.prefix,
							            static_cast<int>(hr), mParser.BurstRead());
							#endif
						}
						else
						{
							#ifndef NO_LOGGING
							LOG_WARNING(mLogData.logger, "[{}] Audio frame buffered but capture failed ({}), retrying",
							            mLogData.prefix, static_cast<int>(hr));
							#endif
						}
						mFrameTs.reset();
						continue;
					}
				}
			}
			else
			{
				CAutoLock lck(&mCaptureCritSec);

				frameCopied = true;

				mPreviousFrameTime = mCurrentFrameTime;
				mCurrentFrameTime = mFrameTs.get(BUFFERING);

				#ifndef NO_LOGGING
				LOG_TRACE_L3(mLogData.logger, "[{}] Audio frame buffered and captured at {}", mLogData.prefix,
				             mCurrentFrameTime);
				#endif

				GetReferenceTime(&now);
				mFrameTs.snap(now, READING);

				memcpy(mFrameBuffer, mCapturedFrame.data, mCapturedFrame.length);
				mFrameBufferLen = mCapturedFrame.length;

				GetReferenceTime(&now);
				mFrameTs.snap(now, READ);
			}
		}

		if (frameCopied)
		{
			mFrameCounter++;
			mLostSince = 0;

			#ifndef NO_LOGGING
			LOG_TRACE_L3(mLogData.logger, "[{}] Reading frame {}", mLogData.prefix, mFrameCounter);
			#endif

			#ifdef RECORD_RAW
			#ifndef NO_LOGGING
			LOG_TRACE_L3(mLogData.logger, "[{}] raw,{},{}", mLogData.prefix, mFrameCounter, maxFrameLengthInBytes);
			#endif
			fwrite(mFrameBuffer, maxFrameLengthInBytes, 1, mRawFile);
			#endif

			// HDMI HBR relabelled as 24 bit LPCM by an HDMI matrix arrives as line code, see docs/hbr-over-lpcm-plan.md
			const auto& sigStatus = mAudioSignal.signalStatus;
			const auto hbrEligible = proDevice && sigStatus.bLPCM && sigStatus.cBitsPerSample == 24
				&& sigStatus.dwSampleRate == 192000 && sigStatus.wChannelValid == 0x0F;
			auto hbrAction = hbr_line_decoder::action::pcm;
			if (hbrEligible)
			{
				if (!mHbrActive)
				{
					ResetHbr();
					mHbrActive = true;
					#ifndef NO_LOGGING
					LOG_INFO(mLogData.logger, "[{}] 8 channel 24 bit 192 kHz LPCM, checking for HBR line code",
					         mLogData.prefix);
					#endif
				}
				const auto hbr = mHbrDecoder.Process(
					reinterpret_cast<const uint32_t*>(mAudioSignal.frameInfo.adwSamples),
					mAudioSignal.frameInfo.iFrame, mAudioSignal.frameInfo.llTimestamp);
				if (hbr.resetParser)
				{
					mParser.Reset();
				}
				hbrAction = hbr.act;
				PublishHbrState(mHbrStatus.OnDecoded(hbr, mHbrDecoder.State(), GetTickCount64()));

				#ifndef NO_LOGGING
				if (hbr.lostFrame)
				{
					LOG_WARNING(mLogData.logger, "[{}] HBR lost frame before {} (iFrame {} ts {})", mLogData.prefix,
					            mFrameCounter, mAudioSignal.frameInfo.iFrame, mAudioSignal.frameInfo.llTimestamp);
				}
				if (hbr.missedHeader)
				{
					LOG_WARNING(mLogData.logger, "[{}] HBR burst header missing in frame {}", mLogData.prefix,
					            mFrameCounter);
				}
				if (hbr.parityErrors > 0)
				{
					LOG_WARNING(mLogData.logger, "[{}] HBR {} parity errors in frame {} ({} in total)", mLogData.prefix,
					            hbr.parityErrors, mFrameCounter, mHbrDecoder.ParityErrors());
				}
				if (hbr.stateChanged)
				{
					const auto& hs = mHbrDecoder.State();
					LOG_WARNING(mLogData.logger, "[{}] HBR locked: {} slot: {} swapped: {} usable: {} line code: {}",
					            mLogData.prefix, hs.locked, hs.slot, hs.swapped, hs.usable, hs.lineCode);
				}
				#endif

				const auto& hs = mHbrDecoder.State();
				if (hs.locked && !hs.usable)
				{
					PublishStatusNote(std::format("HBR slot {} unusable", hs.slot));
				}
				else if (hbrAction == hbr_line_decoder::action::silent)
				{
					PublishStatusNote("HBR not locked");
				}
			}
			else
			{
				if (mHbrActive)
				{
					ResetHbr();
				}
				if (proDevice && !mNoChannels)
				{
					PublishHbrState(mHbrStatus.OnOther(GetTickCount64()));
				}
			}

			if (hbrEligible && hbrAction != hbr_line_decoder::action::pcm)
			{
				// never deliver line code as PCM, it is loud noise
				if (hbrAction != hbr_line_decoder::action::bitstream)
				{
					continue;
				}
				// 16 bit IEC 61937 words now, LoadFormat sets this back to 24 bits each time round
				newAudioFormat.bitDepth = 16;
				newAudioFormat.bitDepthInBytes = 2;
				memcpy(mCompressedBuffer, mHbrDecoder.Output(), hbr_line_decoder::output_bytes);
				// the decoder sees every frame so the parser must too, whatever the probe would do
				auto res = ParseBitstreamBuffer(hbr_line_decoder::output_bytes, &newAudioFormat, &newAudioFormat.codec);
				if (!OnBitstreamParsed(res, &newAudioFormat))
				{
					continue;
				}
			}
			else if (hbrEligible)
			{
				// the decoder has decided it is PCM, a probe would only hold it back for longer
				mDetectedCodec = PCM;
				mProbeOnTimer = false;
				mSinceLast = 0;
			}
			else
			{
				const auto mightBeBitstream = newAudioFormat.fs >= 48000 && mSinceLast < mBitstreamDetectionWindowLength;
				const auto examineBitstream = proDevice && (newAudioFormat.codec != PCM || mightBeBitstream ||
					mParser.BurstSize() > 0);
				if (examineBitstream)
				{
					#ifndef NO_LOGGING
					if (!mProbeOnTimer && newAudioFormat.codec == PCM)
					{
						LOG_TRACE_L2(mLogData.logger,
						             "[{}] Bitstream probe in frame {} - {} {} Hz (since: {} len: {} burst: {})",
						             mLogData.prefix, mFrameCounter,
						             codecNames[newAudioFormat.codec], newAudioFormat.fs, mSinceLast,
						             mBitstreamDetectionWindowLength, mParser.BurstSize());
					}
					#endif

					CopyToBitstreamBuffer(mFrameBuffer, &newAudioFormat);

					uint16_t bufferSize = newAudioFormat.bitDepthInBytes * MWCAP_AUDIO_SAMPLES_PER_FRAME *
						newAudioFormat.inputChannelCount;
					auto res = ParseBitstreamBuffer(bufferSize, &newAudioFormat, &newAudioFormat.codec);
					if (S_OK == res || S_PARTIAL_DATABURST == res)
					{
						if (!OnBitstreamParsed(res, &newAudioFormat))
						{
							continue;
						}
					}
					else
					{
						if (++mSinceLast < mBitstreamDetectionWindowLength)
						{
							// skip to the next frame if we're in the initial probe otherwise allow publication downstream to continue
							if (!mProbeOnTimer)
							{
								continue;
							}
						}
						else
						{
							#ifndef NO_LOGGING
							if (mSinceLast == mBitstreamDetectionWindowLength)
							{
								LOG_TRACE_L1(mLogData.logger,
								             "[{}] Probe complete after {} frames, not bitstream (timer? {})",
								             mLogData.prefix, mSinceLast, mProbeOnTimer);
							}
							#endif
							mProbeOnTimer = false;
							mDetectedCodec = PCM;
							mParser.ResetBytesSincePaPb();
						}
					}
				}
				else
				{
					mSinceLast++;
				}
				if (proDevice && mSinceLast >= std::lround(mBitstreamDetectionWindowLength * bitstreamDetectionRetryAfter))
				{
					#ifndef NO_LOGGING
					LOG_TRACE_L1(mLogData.logger, "[{}] Triggering bitstream probe after {} frames", mLogData.prefix,
					             mSinceLast);
					#endif
					mProbeOnTimer = true;
					mSinceLast = 0;
					mParser.ResetBytesSincePaPb();
				}
			}

			// don't try to publish PAUSE_OR_NULL downstream
			if (mDetectedCodec == PAUSE_OR_NULL)
			{
				mSinceCodecChange = 0;
				continue;
			}

			// what was detected is the MAT, if that is where the PCM came from
			if (newAudioFormat.matSamples == 0)
			{
				newAudioFormat.codec = mDetectedCodec;
				mMatActive = false;
			}

			// detect format changes
			if (ShouldChangeMediaType(&newAudioFormat))
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger, "[{}] AudioFormat changed! Attempting to reconnect", mLogData.prefix);
				#endif

				CMediaType proposedMediaType(m_mt);
				AudioFormatToMediaType(&proposedMediaType, &newAudioFormat);
				auto hr = DoChangeMediaType(&proposedMediaType, &newAudioFormat);
				if (FAILED(hr))
				{
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger,
					            "[{}] AudioFormat changed but not able to reconnect ({:#08x}) retry after backoff",
					            mLogData.prefix, static_cast<unsigned long>(hr));
					#endif

					if (newAudioFormat.matSamples > 0 && newAudioFormat.outputChannelCount > 8)
					{
						#ifndef NO_LOGGING
						LOG_WARNING(mLogData.logger, "[{}] {} channels refused, using 7.1 instead", mLogData.prefix,
						            newAudioFormat.outputChannelCount);
						#endif
						mRefusedLayout = mMatDecoder.Layout();
						continue;
					}
					PublishStatusNote(std::format("Rejected: {}", codecNames[newAudioFormat.codec]));
					BACKOFF;
					continue;
				}

				mFilter->OnAudioSignalLoaded(&mAudioSignal);
				mFilter->OnAudioFormatLoaded(&mAudioFormat);
			}

			if (newAudioFormat.codec == PCM || mParser.PayloadSize() > 0)
			{
				OnAudioDelivered();
				retVal = audio_capture_pin::GetDeliveryBuffer(ppSample, pStartTime, pEndTime, dwFlags);
				GetReferenceTime(&now);
				mFrameTs.snap(now, BUFFER_ALLOCATED);

				if (SUCCEEDED(retVal))
				{
					hasFrame = true;
				}
				else
				{
					mSinceCodecChange = 0;
					#ifndef NO_LOGGING
					LOG_WARNING(mLogData.logger,
					            "[{}] Audio frame buffered but unable to get delivery buffer, retry after backoff",
					            mLogData.prefix);
					#endif
				}
			}
		}

		if (!hasFrame)
		{
			mFrameTs.reset();
			SHORT_BACKOFF;
		}
	}
	return retVal;
}

HRESULT magewell_audio_capture_pin::FillBuffer(IMediaSample* pms)
{
	auto retVal = S_OK;

	if (CheckStreamState(nullptr) == STREAM_DISCARDING)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L1(mLogData.logger, "[{}] Stream is discarding", mLogData.prefix);
		#endif

		return S_FALSE;
	}

	BYTE* pmsData;
	pms->GetPointer(&pmsData);
	auto sampleSize = pms->GetSize();
	auto bytesCaptured = 0L;
	auto samplesCaptured = 0;

	if (mAudioFormat.matSamples > 0)
	{
		ResizeMetrics(static_cast<double>(mAudioFormat.fs) / mAudioFormat.matSamples);
		samplesCaptured = mAudioFormat.matSamples;
		bytesCaptured = mMatDecoder.OutputBytes();
		if (bytesCaptured > sampleSize)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Truncating {} bytes of PCM to fit the {} byte sample", mLogData.prefix,
			          bytesCaptured, sampleSize);
			#endif
			bytesCaptured = sampleSize;
		}
		memcpy(pmsData, mMatDecoder.Output(), bytesCaptured);
		pms->SetActualDataLength(bytesCaptured);
	}
	else if (mAudioFormat.codec != PCM)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger, "[{}] Sending {} {} bytes", mLogData.prefix, mParser.PayloadSize(),
		             codecNames[mAudioFormat.codec]);
		#endif

		long payloadSize = mParser.PayloadSize();
		if (payloadSize > sampleSize)
		{
			#ifndef NO_LOGGING
			LOG_ERROR(mLogData.logger, "[{}] Truncating {} byte payload to fit the {} byte sample", mLogData.prefix,
			          payloadSize, sampleSize);
			#endif
			payloadSize = sampleSize;
		}
		memcpy(pmsData, mParser.Payload(), payloadSize);
		pms->SetActualDataLength(payloadSize);
		// TODO this is wrong but possibly has no impact
		samplesCaptured = MWCAP_AUDIO_SAMPLES_PER_FRAME;
		bytesCaptured = payloadSize;
		mParser.PayloadSent();
		ResizeMetrics(mParser.RefreshRate());
	}
	else if (!usesProAudio(mFilter->GetDeviceType()))
	{
		samplesCaptured = mFrameBufferLen / (mAudioFormat.inputChannelCount * mAudioFormat.bitDepthInBytes);
		ResizeMetrics(static_cast<double>(mAudioFormat.fs) / samplesCaptured);
		memcpy(pmsData, mFrameBuffer, mFrameBufferLen);
		bytesCaptured = mFrameBufferLen;
		pms->SetActualDataLength(std::min(bytesCaptured, sampleSize));
	}
	else
	{
		ResizeMetrics(static_cast<double>(mAudioFormat.fs) / MWCAP_AUDIO_SAMPLES_PER_FRAME);

		// channel order on input is L0-L3,R0-R3 which has to be remapped to L0,R0,L1,R1,L2,R2,L3,R3
		// each 4 byte sample is left zero padded if the incoming stream is a lower bit depth (which is typically the case for HDMI audio)
		// must also apply the channel offsets to ensure each input channel is offset as necessary to be written to the correct output channel index
		auto outputChannelIdxL = -1;
		auto outputChannelIdxR = -1;
		auto outputChannels = -1;
		auto mustRescaleLfe = mAudioFormat.lfeLevelAdjustment != unity; // NOLINT(clang-diagnostic-float-equal)

		#ifndef NO_LOGGING
		if (mustRescaleLfe)
		{
			LOG_ERROR(mLogData.logger, "[{}] ERROR! Rescale LFE not implemented!", mLogData.prefix);
		}
		#endif

		for (auto pairIdx = 0; pairIdx < mAudioFormat.inputChannelCount / 2; ++pairIdx)
		{
			auto channelIdxL = pairIdx * 2;
			auto outputOffsetL = mAudioFormat.channelOffsets[channelIdxL];
			if (outputOffsetL != not_present) outputChannelIdxL = ++outputChannels;

			auto channelIdxR = channelIdxL + 1;
			auto outputOffsetR = mAudioFormat.channelOffsets[channelIdxR];
			if (outputOffsetR != not_present) outputChannelIdxR = ++outputChannels;

			if (outputOffsetL == not_present && outputOffsetR == not_present) continue;

			for (auto sampleIdx = 0; sampleIdx < MWCAP_AUDIO_SAMPLES_PER_FRAME; sampleIdx++)
			{
				auto inByteStartIdxL = sampleIdx * MWCAP_AUDIO_MAX_NUM_CHANNELS; // scroll to the sample block
				inByteStartIdxL += pairIdx; // scroll to the left channel slot
				inByteStartIdxL *= maxBitDepthInBytes; // convert from slot index to byte index

				auto inByteStartIdxR = sampleIdx * MWCAP_AUDIO_MAX_NUM_CHANNELS; // scroll to the sample block
				inByteStartIdxR += pairIdx + MWCAP_AUDIO_MAX_NUM_CHANNELS / 2;
				// scroll to the left channel slot then jump to the matching right channel
				inByteStartIdxR *= maxBitDepthInBytes; // convert from slot index to byte index

				auto outByteStartIdxL = sampleIdx * mAudioFormat.outputChannelCount; // scroll to the sample block
				outByteStartIdxL += (outputChannelIdxL + outputOffsetL); // jump to the output channel slot
				outByteStartIdxL *= mAudioFormat.bitDepthInBytes; // convert from slot index to byte index

				auto outByteStartIdxR = sampleIdx * mAudioFormat.outputChannelCount; // scroll to the sample block
				outByteStartIdxR += (outputChannelIdxR + outputOffsetR); // jump to the output channel slot
				outByteStartIdxR *= mAudioFormat.bitDepthInBytes; // convert from slot index to byte index

				if (mAudioFormat.lfeChannelIndex == channelIdxL && mustRescaleLfe)
				{
					// PCM in network (big endian) byte order hence have to shift rather than use memcpy
					//   convert to an int
					int sampleValueL = mFrameBuffer[inByteStartIdxL] << 24 | mFrameBuffer[inByteStartIdxL + 1] << 16 |
						mFrameBuffer[inByteStartIdxL + 2] << 8 | mFrameBuffer[inByteStartIdxL + 3];

					int sampleValueR = mFrameBuffer[inByteStartIdxR] << 24 | mFrameBuffer[inByteStartIdxR + 1] << 16 |
						mFrameBuffer[inByteStartIdxR + 2] << 8 | mFrameBuffer[inByteStartIdxR + 3];

					//   adjust gain to a double
					double scaledValueL = mAudioFormat.lfeLevelAdjustment * sampleValueL;
					double scaledValueR = mAudioFormat.lfeLevelAdjustment * sampleValueR;

					// TODO
					//   triangular dither back to 16 or 24 bit PCM

					//   convert back to bytes and write to the sample
				}
				else
				{
					// skip past any zero padding (if any)
					inByteStartIdxL += maxBitDepthInBytes - mAudioFormat.bitDepthInBytes;
					inByteStartIdxR += maxBitDepthInBytes - mAudioFormat.bitDepthInBytes;
					for (int k = 0; k < mAudioFormat.bitDepthInBytes; ++k)
					{
						if (outputOffsetL != not_present)
						{
							auto outIdx = outByteStartIdxL + k;
							bytesCaptured++;
							if (outIdx < sampleSize)
							{
								pmsData[outIdx] = mFrameBuffer[inByteStartIdxL + pcmSourceByte(k, mAudioFormat.bitDepthInBytes)];
							}
							else
							{
								#ifndef NO_LOGGING
								LOG_ERROR(mLogData.logger,
								          "[{}] Skipping L byte {} when sample should only be {} bytes long",
								          mLogData.prefix, outIdx, sampleSize);
								#endif
							}
						}

						if (outputOffsetR != not_present)
						{
							auto outIdx = outByteStartIdxR + k;
							bytesCaptured++;
							if (outIdx < sampleSize)
							{
								pmsData[outIdx] = mFrameBuffer[inByteStartIdxR + pcmSourceByte(k, mAudioFormat.bitDepthInBytes)];
							}
							else
							{
								#ifndef NO_LOGGING
								LOG_ERROR(mLogData.logger,
								          "[{}] Skipping R byte {} when sample should only be {} bytes long",
								          mLogData.prefix, outIdx, sampleSize);
								#endif
							}
						}
					}
				}
				if (pairIdx == 0) samplesCaptured++;
			}
		}
		// the buffer can be larger than this, or say it holds less, if it was last used for another format
		pms->SetActualDataLength(std::min(bytesCaptured, sampleSize));

		#ifdef RECORD_ENCODED
		LOG_TRACE_L3(mLogData.logger, "[{}] pcm_out,{},{}", mLogData.prefix, mFrameCounter, bytesCaptured);
		fwrite(pmsData, bytesCaptured, 1, mEncodedOutFile);
		#endif
	}

	int64_t now;
	GetReferenceTime(&now);
	mFrameTs.snap(now, CONVERTED);

	auto endTime = mCurrentFrameTime;
	if (mAudioFormat.matSamples > 0)
	{
		endTime -= static_cast<int64_t>(mAudioFormat.sampleInterval * mat_pcm_decoder::delay_samples);
	}
	auto startTime = endTime - static_cast<long>(mAudioFormat.sampleInterval * samplesCaptured);

	mFrameTs.end();

	RecordLatency();

	#ifndef NO_LOGGING
	bool isPro = usesProAudio(mFilter->GetDeviceType());
	if (!mLoggedLatencyHeader)
	{
		mLoggedLatencyHeader = true;
		if (isPro)
		{
			LOG_TRACE_L1(mLogData.audioLat,
			             "codec,since,idx,"
			             "waiting,waitComplete,bufferAllocated,"
			             "buffering,buffered,reading,"
			             "read,converted,sysTime,"
			             "bytes,samples,startTime,"
			             "endTime");
		}
		else
		{
			LOG_TRACE_L1(mLogData.audioLat,
			             "codec,since,idx,"
			             "buffering,reading,read,"
			             "converted,sysTime,bytes,"
			             "samples,startTime,endTime");
		}
	}
	auto ts = mFrameTs;
	if (isPro)
	{
		LOG_TRACE_L1(mLogData.audioLat,
		             "{},{},{},"
		             "{},{},{},"
		             "{},{},{},"
		             "{},{},{},"
		             "{},{},{},"
		             "{}",
		             codecNames[mAudioFormat.codec], mSinceCodecChange, mFrameCounter,
		             ts.get(WAITING), ts.get(WAIT_COMPLETE), ts.get(BUFFER_ALLOCATED),
		             ts.get(BUFFERING), ts.get(BUFFERED), ts.get(READING),
		             ts.get(READ), ts.get(CONVERTED), ts.get(COMPLETE),
		             bytesCaptured, samplesCaptured, startTime,
		             endTime);
	}
	else
	{
		LOG_TRACE_L1(mLogData.audioLat,
		             "{},{},{},"
		             "{},{},{},"
		             "{},{},{},"
		             "{},{},{},",
		             codecNames[mAudioFormat.codec], mSinceCodecChange, mFrameCounter,
		             ts.get(BUFFERING), ts.get(READING), ts.get(READ),
		             ts.get(CONVERTED), ts.get(COMPLETE), bytesCaptured,
		             samplesCaptured, startTime, endTime);
	}
	LOG_TRACE_L1(mLogData.logger, "[{}] Captured frame {}", mLogData.prefix, mFrameCounter);
	#endif

	pms->SetTime(&startTime, &endTime);
	pms->SetSyncPoint(mAudioFormat.codec == PCM);
	pms->SetDiscontinuity(mSinceCodecChange < 2 && mAudioFormat.codec != PCM);
	if (mUpdatedMediaType)
	{
		CMediaType cmt(m_mt);
		AM_MEDIA_TYPE* sendMediaType = CreateMediaType(&cmt);
		pms->SetMediaType(sendMediaType);
		DeleteMediaType(sendMediaType);
		mUpdatedMediaType = false;
	}
	if (S_FALSE == HandleStreamStateChange(pms))
	{
		retVal = S_FALSE;
	}
	return retVal;
}

// handles a buffer that held bytes of a data burst, returns true if a payload is ready to deliver
bool magewell_audio_capture_pin::OnBitstreamParsed(HRESULT res, audio_format* newAudioFormat)
{
	if (S_OK != res && S_PARTIAL_DATABURST != res)
	{
		return false;
	}
	const auto detectedCodec = newAudioFormat->codec;
	#ifndef NO_LOGGING
	LOG_TRACE_L2(mLogData.logger, "[{}] Detected bitstream in frame {} {} (res: {:#08x})",
	             mLogData.prefix, mFrameCounter, codecNames[detectedCodec],
	             static_cast<unsigned long>(res));
	#endif
	mProbeOnTimer = false;
	const auto payloadSize = mParser.PayloadSize();
	if (mDetectedCodec == detectedCodec)
	{
		if (payloadSize > 0) mSinceCodecChange++;
	}
	else
	{
		mSinceCodecChange = 0;
		mDetectedCodec = detectedCodec;
	}
	mSinceLast = 0;
	if (payloadSize > 0)
	{
		#ifndef NO_LOGGING
		LOG_TRACE_L3(mLogData.logger,
		             "[{}] Bitstream databurst complete, collected {} bytes from {} frames",
		             mLogData.prefix, payloadSize, ++mDataBurstFrameCount);
		#endif
		newAudioFormat->dataBurstSize = payloadSize;
		mDataBurstFrameCount = 0;
		if (detectedCodec == TRUEHD && iec61937_parser::IsMatPcm(mParser.Payload(), payloadSize))
		{
			// there is no TrueHD in it, so no decoder downstream can play it
			const auto decoded = DecodeMatPcm(newAudioFormat);
			if (!decoded && mAudioFormat.matSamples == 0
				&& iec61937_parser::HasTrueHdSync(mParser.Payload(), payloadSize))
			{
				// it does after all, with a start that is not known
				return true;
			}
			mParser.PayloadSent();
			return decoded;
		}
		return true;
	}
	if (S_PARTIAL_DATABURST == res) mDataBurstFrameCount++;
	return false;
}

#ifndef NO_LOGGING
void magewell_audio_capture_pin::ReportFrame(bool notified)
{
	const auto& st = mAudioSignal.signalStatus;
	const auto& fi = mAudioSignal.frameInfo;
	if (st.bLPCM != mReportedStatus.bLPCM || st.cBitsPerSample != mReportedStatus.cBitsPerSample
		|| st.dwSampleRate != mReportedStatus.dwSampleRate || st.wChannelValid != mReportedStatus.wChannelValid)
	{
		mReportedStatus = st;
		mFrameReport.Reset();
	}
	static_assert(audio_frame_report::samples == MWCAP_AUDIO_SAMPLES_PER_FRAME);
	static_assert(audio_frame_report::slots == MWCAP_AUDIO_MAX_NUM_CHANNELS);
	static_assert(sizeof(DWORD) == sizeof(uint32_t));
	const auto report = mFrameReport.Add(reinterpret_cast<const uint32_t*>(fi.adwSamples), fi.iFrame, fi.llTimestamp,
	                                     fi.cFrameCount, notified);
	if (!report)
	{
		return;
	}
	std::string channelStatus;
	for (size_t i = 0; i < 5; ++i)
	{
		channelStatus += std::format("{:02x} ", st.channelStatus.abyData[i]);
	}
	const auto& ai = mAudioSignal.audioInfo;
	LOG_INFO(mLogData.logger,
	         "[{}] Audio from the card: lpcm {} bits {} fs {} channels {:#x} status valid {} [{}] infoframe coding {} "
	         "channels {} size {} allocation {:#04x} sent as {} {} bit, sync {:#x} flags {:#x}, {}",
	         mLogData.prefix, static_cast<int>(st.bLPCM), static_cast<int>(st.cBitsPerSample), st.dwSampleRate,
	         static_cast<int>(st.wChannelValid), static_cast<int>(st.bChannelStatusValid), channelStatus,
	         static_cast<int>(ai.byAudioCodingType), static_cast<int>(ai.byChannelCount) + 1,
	         static_cast<int>(ai.bySampleSize), static_cast<int>(ai.byChannelAllocation),
	         codecNames[mAudioFormat.codec], static_cast<int>(mAudioFormat.bitDepth), fi.dwSyncCode, fi.dwFlags, *report);
}
#endif

void magewell_audio_capture_pin::LogMatStats()
{
	if (const auto unused = mMatDecoder.UnusedFields(); unused != mMatUnusedFields)
	{
		mMatUnusedFields = unused;
		#ifndef NO_LOGGING
		std::string names;
		for (size_t i = 0; i < std::size(mat_pcm::unused_field_names); ++i)
		{
			if (unused >> i & 1) names += std::format(" {}", mat_pcm::unused_field_names[i]);
		}
		LOG_INFO(mLogData.logger, "[{}] Atmos metadata that is not used:{}", mLogData.prefix, names);
		#endif
	}
	// every 10 seconds
	if (++mMatBursts >= 500)
	{
		mMatBursts = 0;
		const auto [gain, samples] = mMatDecoder.TakeLimiterStats();
		#ifndef NO_LOGGING
		if (samples > 0)
		{
			LOG_INFO(mLogData.logger, "[{}] Atmos turned down by up to {:.1f} dB for {} ms of the last 10 s",
			         mLogData.prefix, -20.0 * std::log10(gain), samples * 1000LL / mat_pcm_decoder::sample_rate);
		}
		#endif
	}
}

bool magewell_audio_capture_pin::DecodeMatPcm(audio_format* newAudioFormat)
{
	if (!mMatActive)
	{
		// positions and failures from before something else was played
		mMatDecoder.Reset();
		mMatFailures = 0;
		mMatActive = true;
	}
	const auto wantedLayout = mFilter->SpeakerLayout();
	if (wantedLayout != mRefusedLayout)
	{
		mRefusedLayout = SPEAKERS_7_1;
	}
	const auto& layout = *findSpeakerLayout(wantedLayout == mRefusedLayout ? SPEAKERS_7_1 : wantedLayout);
	mMatDecoder.SetLayout(layout.id);
	mMatDecoder.SetTestTones(mFilter->SpeakerTest(), mFilter->ToneLevel(), mFilter->ToneSeconds());
	if (!mMatDecoder.Decode(mParser.Payload(), mParser.PayloadSize()))
	{
		if (mAudioFormat.matSamples == 0 && iec61937_parser::HasTrueHdSync(mParser.Payload(), mParser.PayloadSize()))
		{
			return false;
		}
		mMatFailures++;
		#ifndef NO_LOGGING
		if (mMatFailures == 1)
		{
			std::string start;
			for (auto i = 0; i < std::min<int>(mParser.PayloadSize(), 48); ++i)
			{
				start += std::format("{:02x} ", mParser.Payload()[i]);
			}
			LOG_WARNING(mLogData.logger, "[{}] Unable to decode {} byte Dolby MAT burst in frame {}, it starts {}",
			            mLogData.prefix, mParser.PayloadSize(), mFrameCounter, start);
		}
		#endif
		// half a second, one bad burst is only a click
		if (mMatFailures >= 25)
		{
			PublishStatusNote("Dolby MAT not decoded");
		}
		return false;
	}
	mMatFailures = 0;
	LogMatStats();
	#ifndef NO_LOGGING
	if (mAudioFormat.matSamples == 0 || mAudioFormat.outputChannelCount != layout.channelCount)
	{
		LOG_INFO(mLogData.logger, "[{}] Decoding Dolby MAT, {} bed channels and {} objects, to {} PCM", mLogData.prefix,
		         mMatDecoder.BedChannels(), mMatDecoder.Objects() - mMatDecoder.BedChannels(), layout.name);
	}
	#endif
	newAudioFormat->codec = PCM;
	newAudioFormat->matSamples = mat_pcm_decoder::output_samples;
	newAudioFormat->dataBurstSize = 0;
	newAudioFormat->fs = mat_pcm_decoder::sample_rate;
	newAudioFormat->sampleInterval = static_cast<double>(dshowTicksPerSecond) / newAudioFormat->fs;
	newAudioFormat->bitDepth = 24;
	newAudioFormat->bitDepthInBytes = 3;
	newAudioFormat->inputChannelCount = 8;
	newAudioFormat->outputChannelCount = layout.channelCount;
	newAudioFormat->channelMask = layout.channelMask;
	newAudioFormat->channelLayout = layout.channels;
	newAudioFormat->channelOffsets.fill(0);
	newAudioFormat->lfeChannelIndex = 3;
	newAudioFormat->lfeLevelAdjustment = unity;
	newAudioFormat->channelAllocation = 0x13;
	// LoadFormat only works out the channels again if this changes, and it must for the next signal
	newAudioFormat->channelValidityMask = 0;
	return true;
}

void magewell_audio_capture_pin::ResetHbr()
{
	if (mHbrActive)
	{
		mParser.Reset();
	}
	mHbrDecoder.Reset();
	mHbrActive = false;
	mMatActive = false;
	mHbrStatus.RestartSearch();
}

void magewell_audio_capture_pin::PublishHbrState(bool changed)
{
	if (!changed)
	{
		return;
	}
	#ifndef NO_LOGGING
	constexpr const char* names[] = {"none", "no channels", "unusable", "locked"};
	LOG_WARNING(mLogData.logger, "[{}] HBR state: {} attempt: {}", mLogData.prefix,
	            names[static_cast<int>(mHbrStatus.State())], mHbrStatus.Attempt());
	#endif
	mFilter->OnHbrStateChanged(mHbrStatus.State(), mHbrStatus.Attempt(), &mAudioSignal);
}

void magewell_audio_capture_pin::PublishStatusNote(const std::string& note)
{
	if (note == mStatusNote)
	{
		return;
	}
	#ifndef NO_LOGGING
	LOG_WARNING(mLogData.logger, "[{}] No audio delivered: {}", mLogData.prefix, note);
	#endif
	mStatusNote = note;
	audio_format status(mAudioFormat);
	status.statusNote = note;
	mFilter->OnAudioFormatLoaded(&status);
}

void magewell_audio_capture_pin::OnAudioLost(const std::string& reason)
{
	const auto now = GetTickCount64();
	if (mLostSince == 0)
	{
		mLostSince = now;
	}
	// a format change can drop the audio for a moment
	if (now - mLostSince < 1000)
	{
		return;
	}
	const auto& st = mAudioSignal.signalStatus;
	const auto& ai = mAudioSignal.audioInfo;
	if (reason != mStatusNote || memcmp(&mLostStatus, &st, sizeof(st)) != 0 || memcmp(&mLostInfo, &ai, sizeof(ai)) != 0)
	{
		mLostStatus = st;
		mLostInfo = ai;
		mFilter->OnAudioSignalLoaded(&mAudioSignal);
	}
	PublishStatusNote(reason);
}

void magewell_audio_capture_pin::OnAudioDelivered()
{
	if (mStatusNote.empty())
	{
		return;
	}
	mStatusNote.clear();
	mFilter->OnAudioSignalLoaded(&mAudioSignal);
	mFilter->OnAudioFormatLoaded(&mAudioFormat);
}

void magewell_audio_capture_pin::StopCapture()
{
	if (usesProAudio(mFilter->GetDeviceType()))
	{
		MWStopAudioCapture(mFilter->GetChannelHandle());
	}
	else
	{
		if (mAudioCapture)
		{
			mAudioCapture.reset();
		}
	}
}

bool magewell_audio_capture_pin::ProposeBuffers(ALLOCATOR_PROPERTIES* pProperties)
{
	if (mAudioFormat.codec == PCM)
	{
		pProperties->cbBuffer = GetSamplesPerFrame(mAudioFormat) * mAudioFormat.bitDepthInBytes * mAudioFormat.
			outputChannelCount;
	}
	else
	{
		pProperties->cbBuffer = compressedAudioBufferSize(mAudioFormat.codec, mAudioFormat.dataBurstSize);
	}
	if (pProperties->cBuffers < 1)
	{
		pProperties->cBuffers = 16;
		return false;
	}
	return true;
}

// copies the inbound byte stream into a format that can be probed, in the format of the frame being parsed
void magewell_audio_capture_pin::CopyToBitstreamBuffer(const BYTE* buf, const audio_format* format)
{
	// copies from input to output skipping zero bytes and with a byte swap per sample
	auto bytesCopied = 0;
	for (auto pairIdx = 0; pairIdx < format->inputChannelCount / 2; ++pairIdx)
	{
		for (auto sampleIdx = 0; sampleIdx < MWCAP_AUDIO_SAMPLES_PER_FRAME; sampleIdx++)
		{
			int inStartL = (sampleIdx * MWCAP_AUDIO_MAX_NUM_CHANNELS + pairIdx) * maxBitDepthInBytes;
			int inStartR = (sampleIdx * MWCAP_AUDIO_MAX_NUM_CHANNELS + pairIdx + MWCAP_AUDIO_MAX_NUM_CHANNELS / 2) *
				maxBitDepthInBytes;
			// a pair is 2 channels wide so pair N starts at channel 2N in the interleaved output
			int outStart = (sampleIdx * format->inputChannelCount + pairIdx * 2) * format->bitDepthInBytes;
			for (int byteIdx = 0; byteIdx < format->bitDepthInBytes; ++byteIdx)
			{
				auto outL = outStart + byteIdx;
				auto outR = outStart + format->bitDepthInBytes + byteIdx;
				auto inL = inStartL + maxBitDepthInBytes - byteIdx - 1;
				auto inR = inStartR + maxBitDepthInBytes - byteIdx - 1;
				// byte swap because compressed audio is big endian 
				mCompressedBuffer[outL] = buf[inL];
				mCompressedBuffer[outR] = buf[inR];
				bytesCopied += 2;
			}
		}
	}
	#ifdef RECORD_ENCODED
	LOG_TRACE_L3(mLogData.logger, "[{}] encoder_in,{},{}", mLogData.prefix, mFrameCounter, bytesCopied);
	fwrite(mCompressedBuffer, bytesCopied, 1, mEncodedInFile);
	#endif
}

// probes mCompressedBuffer for the codec based on format of the IEC 61937 dataframes and/or copies the content to the
// data burst buffer
HRESULT magewell_audio_capture_pin::ParseBitstreamBuffer(uint16_t bufSize, const audio_format* format,
                                                         codec* detectedCodec)
{
	iec61937_parser::parse_events ev;
	const auto res = mParser.Parse(mCompressedBuffer, bufSize, format->fs, MWCAP_AUDIO_SAMPLES_PER_FRAME,
	                               *detectedCodec, ev);

	#ifndef NO_LOGGING
	if (ev.foundPaPb)
	{
		LOG_TRACE_L2(mLogData.logger, "[{}] Found PaPb ({} since last)", mLogData.prefix, ev.paPbBytesSinceLast);
	}
	if (ev.unknownDataType)
	{
		LOG_WARNING(mLogData.logger, "[{}] Unknown IEC61937 datatype {} will be treated as PAUSE", mLogData.prefix,
		            ev.unknownDataTypeValue);
	}
	if (ev.droppedOversizeBurst)
	{
		LOG_WARNING(mLogData.logger, "[{}] Dropped TrueHD burst of {} bytes, more than fits in the repetition period",
		            mLogData.prefix, ev.droppedBurstSize);
	}
	if (ev.enteredPause)
	{
		LOG_TRACE_L2(mLogData.logger, "[{}] Found PAUSE_OR_NULL ({}) with burst size {}, start skipping",
		             mLogData.prefix, ev.pauseDataType, ev.pauseBurstSize);
	}
	if (ev.exitedPause)
	{
		LOG_TRACE_L2(mLogData.logger, "[{}] Exiting PAUSE_OR_NULL skip mode", mLogData.prefix);
	}
	if (ev.foundCodec)
	{
		LOG_TRACE_L2(mLogData.logger, "[{}] Found codec {} with burst size {}", mLogData.prefix,
		             codecNames[ev.foundCodecType], ev.foundBurstSize);
	}
	#endif

	#ifdef RECORD_ENCODED
	if (ev.completedBurst)
	{
		LOG_TRACE_L3(mLogData.logger, "[{}] encoder_out,{},{}", mLogData.prefix, mFrameCounter, mParser.PayloadSize());
		fwrite(mParser.Payload(), mParser.PayloadSize(), 1, mEncodedOutFile);
	}
	#endif

	switch (res)
	{
	case iec61937_parser::parse_result::ok:
		return S_OK;
	case iec61937_parser::parse_result::partial_burst:
		return S_PARTIAL_DATABURST;
	case iec61937_parser::parse_result::possible_bitstream:
		return S_POSSIBLE_BITSTREAM;
	case iec61937_parser::parse_result::nothing:
	default:
		return S_FALSE;
	}
}

void magewell_audio_capture_pin::LoadFormat(audio_format* audioFormat, const audio_signal* audioSignal) const
{
	auto audioIn = *audioSignal;
	auto currentChannelAlloc = audioFormat->channelAllocation;
	auto currentChannelMask = audioFormat->channelValidityMask;
	audioFormat->matSamples = 0;
	if (!usesProAudio(mFilter->GetDeviceType()))
	{
		audioFormat->fs = 48000;
	}
	else
	{
		audioFormat->fs = audioIn.signalStatus.dwSampleRate;
	}
	audioFormat->bitDepth = audioIn.signalStatus.cBitsPerSample;
	audioFormat->bitDepthInBytes = audioFormat->bitDepth / 8;
	audioFormat->codec = audioIn.signalStatus.bLPCM ? PCM : BITSTREAM;
	audioFormat->sampleInterval = static_cast<double>(dshowTicksPerSecond) / audioFormat->fs;
	audioFormat->channelAllocation = audioIn.audioInfo.byChannelAllocation;
	audioFormat->channelValidityMask = audioIn.signalStatus.wChannelValid;

	if (audioFormat->channelAllocation == currentChannelAlloc && audioFormat->channelValidityMask == currentChannelMask)
	{
		// no change, leave untouched [inputChannelCount, outputChannelCount, channelMask, channelOffsets]
	}
	else
	{
		// https://ia903006.us.archive.org/11/items/CEA-861-E/CEA-861-E.pdf 
		if (audioIn.signalStatus.wChannelValid & (0x01 << 0))
		{
			if (audioIn.signalStatus.wChannelValid & (0x01 << 1))
			{
				if (audioIn.signalStatus.wChannelValid & (0x01 << 2))
				{
					if (audioIn.signalStatus.wChannelValid & (0x01 << 3))
					{
						audioFormat->inputChannelCount = 8;
						audioFormat->outputChannelCount = 8;
						audioFormat->channelMask = KSAUDIO_SPEAKER_7POINT1_SURROUND;
						audioFormat->channelOffsets.fill(0);
						// swap LFE and FC
						audioFormat->channelOffsets[2] = 1;
						audioFormat->channelOffsets[3] = -1;
						audioFormat->lfeChannelIndex = 2;
						audioFormat->channelLayout = "FL FR FC LFE BL BR SL SR";
					}
					else
					{
						audioFormat->inputChannelCount = 6;
						audioFormat->outputChannelCount = 6;
						audioFormat->channelMask = KSAUDIO_SPEAKER_5POINT1;
						audioFormat->channelOffsets.fill(0);
						audioFormat->channelOffsets[2] = 1;
						audioFormat->channelOffsets[3] = -1;
						audioFormat->channelOffsets[6] = not_present;
						audioFormat->channelOffsets[7] = not_present;
						audioFormat->lfeChannelIndex = 2;
						audioFormat->channelLayout = "FL FR FC LFE BL BR";
					}
				}
				else
				{
					audioFormat->inputChannelCount = 4;
					audioFormat->outputChannelCount = 4;
					audioFormat->channelMask = KSAUDIO_SPEAKER_3POINT1;
					audioFormat->channelOffsets.fill(not_present);
					audioFormat->channelOffsets[0] = 0;
					audioFormat->channelOffsets[1] = 0;
					audioFormat->channelOffsets[2] = 1;
					audioFormat->channelOffsets[3] = -1;
					audioFormat->lfeChannelIndex = 2;
					audioFormat->channelLayout = "FL FR FC LFE";
				}
			}
			else
			{
				audioFormat->inputChannelCount = 2;
				audioFormat->outputChannelCount = 2;
				audioFormat->channelMask = KSAUDIO_SPEAKER_STEREO;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->lfeChannelIndex = not_present;
				audioFormat->channelLayout = "FL FR";
			}

			// CEA-861-E Table 28
			switch (audioFormat->channelAllocation)
			{
			case 0x00:
				// FL FR
				audioFormat->channelLayout = "FL FR";
				break;
			case 0x01:
				// FL FR LFE --
				audioFormat->channelLayout = "FL FR LFE";
				audioFormat->channelMask = KSAUDIO_SPEAKER_2POINT1;
				audioFormat->inputChannelCount = 4;
				audioFormat->outputChannelCount = 3;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x02:
				// FL FR -- FC
				audioFormat->channelLayout = "FL FR FC";
				audioFormat->channelMask = KSAUDIO_SPEAKER_3POINT0;
				audioFormat->inputChannelCount = 4;
				audioFormat->outputChannelCount = 3;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x03:
				// FL FR LFE FC
				audioFormat->channelLayout = "FL FR FC LFE";
				audioFormat->channelMask = KSAUDIO_SPEAKER_3POINT1;
				audioFormat->inputChannelCount = 4;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1; // LFE -> FC
				audioFormat->channelOffsets[3] = -1; // FC -> LFE
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x04:
				// FL FR -- -- RC --
				audioFormat->channelLayout = "FL FR RC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 3;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x05:
				// FL FR LFE -- RC --
				audioFormat->channelLayout = "FL FR LFE RC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x06:
				// FL FR -- FC RC --
				audioFormat->channelLayout = "FL FR FC RC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets.fill(not_present);
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x07:
				// FL FR LFE FC RC --
				audioFormat->channelLayout = "FL FR LFE FC RC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x08:
				// FL FR -- -- RL RR
				audioFormat->channelLayout = "FL FR RL RR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT |
					SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				break;
			case 0x09:
				// FL FR LFE -- RL RR
				audioFormat->channelLayout = "FL FR LFE RL RR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x0A:
				// FL FR -- FC RL RR
				audioFormat->channelLayout = "FL FR FC RL RR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x0B:
				// FL FR LFE FC BL BR
				audioFormat->channelLayout = "FL FR FC LFE BL BR";
				audioFormat->channelMask = KSAUDIO_SPEAKER_5POINT1;
				audioFormat->inputChannelCount = 6;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x0C:
				// FL FR -- -- RL RR RC --
				audioFormat->channelLayout = "FL FR BL BR BC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT |
					SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x0D:
				// FL FR LFE -- RL RR RC --
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER;
				audioFormat->channelLayout = "FL FR LFE BL BR BC";
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x0E:
				// FL FR -- FC RL RR RC --
				audioFormat->channelLayout = "FL FR FC BL BR BC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x0F:
				// FL FR LFE FC RL RR RC --
				audioFormat->channelLayout = "FL FR FC LFE BL BR BC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_LOW_FREQUENCY | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x10:
				// FL FR -- -- RL RR RLC RRC
				audioFormat->channelLayout = "FL FR BL BR SL SR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_SIDE_LEFT |
					SPEAKER_SIDE_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = 2;
				audioFormat->channelOffsets[6] = -2;
				audioFormat->channelOffsets[7] = -2;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x11:
				// FL FR LFE -- RL RR RLC RRC
				audioFormat->channelLayout = "FL FR LFE BL BR SL SR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = 2;
				audioFormat->channelOffsets[6] = -2;
				audioFormat->channelOffsets[7] = -2;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x12:
				// FL FR -- FC RL RR RLC RRC
				audioFormat->channelLayout = "FL FR FC BL BR SL SR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = 2;
				audioFormat->channelOffsets[6] = -2;
				audioFormat->channelOffsets[7] = -2;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x13:
				// FL FR LFE FC RL RR RLC RRC (RL = side, RLC = back)
				audioFormat->channelLayout = "FL FR FC LFE BL BR SL SR";
				audioFormat->channelMask = KSAUDIO_SPEAKER_7POINT1_SURROUND;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = 2;
				audioFormat->channelOffsets[6] = -2;
				audioFormat->channelOffsets[7] = -2;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x14:
				// FL FR -- -- -- -- FLC FRC
				audioFormat->channelLayout = "FL FR FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_LEFT_OF_CENTER |
					SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = not_present;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x15:
				// FL FR LFE -- -- -- FLC FRC
				audioFormat->channelLayout = "FL FR LFE FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = not_present;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x16:
				// FL FR -- FC -- -- FLC FRC
				audioFormat->channelLayout = "FL FR FC FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = not_present;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x17:
				// FL FR LFE FC -- -- FLC FRC
				audioFormat->channelLayout = "FL FR FC LFE FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = not_present;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x18:
				// FL FR -- -- RC -- FLC FRC
				audioFormat->channelLayout = "FL FR RC FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_CENTER |
					SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = -1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x19:
				// FL FR LFE -- RC -- FLC FRC
				audioFormat->channelLayout = "FL FR LFE RC FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_CENTER | SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = -1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x1A:
				// FL FR -- FC RC -- FLC FRC
				audioFormat->channelLayout = "FL FR FC RC FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_CENTER | SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = -1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x1B:
				// FL FR LFE FC RC -- FLC FRC
				audioFormat->channelLayout = "FL FR FC LFE RC FLC FRC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_CENTER | SPEAKER_FRONT_LEFT_OF_CENTER |
					SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 2;
				audioFormat->channelOffsets[5] = not_present;
				audioFormat->channelOffsets[6] = -1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x1C:
				// FL FR -- -- RL RR FLC FRC
				audioFormat->channelLayout = "FL FR BL BR FLC FLR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT |
					SPEAKER_BACK_RIGHT | SPEAKER_FRONT_LEFT_OF_CENTER | SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x1D:
				// FL FR LFE -- RL RR FLC FRC
				audioFormat->channelLayout = "FL FR LFE BL BR FLC FLR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_FRONT_LEFT_OF_CENTER |
					SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x1E:
				// FL FR -- FC RL RR FLC FRC
				audioFormat->channelLayout = "FL FR FC BL BR FLC FLR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_FRONT_LEFT_OF_CENTER |
					SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x1F:
				// FL FR LFE FC RL RR FLC FRC
				audioFormat->channelLayout = "FL FR LFE FC BL BR FLC FLR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_FRONT_LEFT_OF_CENTER |
					SPEAKER_FRONT_RIGHT_OF_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x20:
				// FL FR -- FC RL RR FCH --
				audioFormat->channelLayout = "FL FR FC BL BR TFC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x21:
				// FL FR LFE FC RL RR FCH --
				audioFormat->channelLayout = "FL FR FC LFE BL BR TFC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x22:
				// FL FR -- FC RL RR -- TC
				audioFormat->channelLayout = "FL FR FC BL BR TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x23:
				// FL FR LFE FC RL RR -- TC
				audioFormat->channelLayout = "FL FR FC LFE BL BR TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x24:
				// FL FR -- -- RL RR FLH FRH
				audioFormat->channelLayout = "FL FR BL BR TFL TFR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT |
					SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_LEFT | SPEAKER_TOP_FRONT_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x25:
				// FL FR LFE -- RL RR FLH FRH
				audioFormat->channelLayout = "FL FR LFE BL BR TFL TFR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_LEFT | SPEAKER_TOP_FRONT_LEFT | SPEAKER_TOP_FRONT_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x26:
				// FL FR -- -- RL RR FLW FRW (WIDE not supported by Windows, discarded)
				audioFormat->channelLayout = "FL FR BL BR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT |
					SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 4;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x27:
				// FL FR LFE -- RL RR FLW FRW (WIDE not supported by Windows, discarded)
				audioFormat->channelLayout = "FL FR LFE BL BR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_BACK_LEFT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x28:
				// FL FR -- FC RL RR RC TC
				audioFormat->channelLayout = "FL FR FC BL BR BC TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER | SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x29:
				// FL FR LFE FC RL RR RC TC
				audioFormat->channelLayout = "FL FR FC LFE BL BR BC TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER |
					SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x2A:
				// FL FR -- FC RL RR RC FCH
				audioFormat->channelLayout = "FL FR FC BL BR BC TFC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER | SPEAKER_TOP_FRONT_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x2B:
				// FL FR LFE FC RL RR RC FCH
				audioFormat->channelLayout = "FL FR FC LFE BL BR BC TFC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_BACK_CENTER |
					SPEAKER_TOP_FRONT_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x2C:
				// FL FR -- FC RL RR FCH TC
				audioFormat->channelLayout = "FL FR FC BL BR TFC TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_CENTER | SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 0;
				audioFormat->channelOffsets[3] = not_present;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x2D:
				// FL FR LFE FC RL RR FCH TC
				audioFormat->channelLayout = "FL FR FC LFE BL BR TFC TC";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_CENTER |
					SPEAKER_TOP_CENTER;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 1;
				audioFormat->channelOffsets[7] = -1;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x2E:
				// FL FR -- FC RL RR FLH FRH
				audioFormat->channelLayout = "FL FR FC BL BR TFL TFR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_LEFT | SPEAKER_TOP_FRONT_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 7;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x2F:
				// FL FR LFE FC RL RR FLH FRH
				audioFormat->channelLayout = "FL FR FC LFE BL BR TFL TFR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT | SPEAKER_TOP_FRONT_LEFT |
					SPEAKER_TOP_FRONT_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 8;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = 0;
				audioFormat->channelOffsets[7] = 0;
				audioFormat->lfeChannelIndex = 2;
				break;
			case 0x30:
				// FL FR -- FC RL RR FLW FRW (WIDE not supported by Windows, discarded)
				audioFormat->channelLayout = "FL FR FC BL BR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER |
					SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 5;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = not_present;
				audioFormat->channelOffsets[3] = 0;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = not_present;
				break;
			case 0x31:
				// FL FR LFE FC RL RR FLW FRW (WIDE not supported by Windows, discarded)
				audioFormat->channelLayout = "FL FR FC LFE BL BR";
				audioFormat->channelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_LOW_FREQUENCY |
					SPEAKER_FRONT_CENTER | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
				audioFormat->inputChannelCount = 8;
				audioFormat->outputChannelCount = 6;
				audioFormat->channelOffsets[0] = 0;
				audioFormat->channelOffsets[1] = 0;
				audioFormat->channelOffsets[2] = 1;
				audioFormat->channelOffsets[3] = -1;
				audioFormat->channelOffsets[4] = 0;
				audioFormat->channelOffsets[5] = 0;
				audioFormat->channelOffsets[6] = not_present;
				audioFormat->channelOffsets[7] = not_present;
				audioFormat->lfeChannelIndex = 2;
				break;
			default:
				// ignore
				break;
			}

			// CEA-861-E Table 31
			audioFormat->lfeLevelAdjustment = audioIn.audioInfo.byLFEPlaybackLevel == 0x2 ? minus_10db : unity;
		}
		else
		{
			audioFormat->inputChannelCount = 0;
			audioFormat->outputChannelCount = 0;
			audioFormat->channelOffsets.fill(not_present);
			audioFormat->lfeChannelIndex = not_present;
		}
	}
}
