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
#ifndef MW_AUDIO_CAPTURE_PIN_HEADER
#define MW_AUDIO_CAPTURE_PIN_HEADER

#define NOMINMAX // quill does not compile without this

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include "mw_capture_filter.h"
#include "audio_capture_pin.h"
#include "iec61937_parser.h"
#include "hbr_line_decoder.h"
#include "hbr_status_tracker.h"
#include "mat_pcm_decoder.h"
#include "audio_frame_report.h"

/**
 * An audio stream flowing from the capture device to an output pin.
 */
class magewell_audio_capture_pin final :
	public hdmi_audio_capture_pin<magewell_capture_filter>
{
public:
	magewell_audio_capture_pin(HRESULT* phr, magewell_capture_filter* pParent, bool pPreview);
	~magewell_audio_capture_pin() override;

	void CopyToBitstreamBuffer(const BYTE* buf, const audio_format* format);
	HRESULT ParseBitstreamBuffer(uint16_t bufSize, const audio_format* format, codec* detectedCodec);

	//////////////////////////////////////////////////////////////////////////
	//  CBaseOutputPin
	//////////////////////////////////////////////////////////////////////////
	HRESULT GetDeliveryBuffer(__deref_out IMediaSample** ppSample, __in_opt REFERENCE_TIME* pStartTime,
	                          __in_opt REFERENCE_TIME* pEndTime, DWORD dwFlags) override;

	//////////////////////////////////////////////////////////////////////////
	//  CSourceStream
	//////////////////////////////////////////////////////////////////////////
	HRESULT OnThreadCreate(void) override;
	HRESULT FillBuffer(IMediaSample* pms) override;

	//////////////////////////////////////////////////////////////////////////
	//  IAmTimeAware
	//////////////////////////////////////////////////////////////////////////
	void SetStopTime(LONGLONG streamStopTime) override
	{
		mStreamStartTime = -1LL;
		mStreamStopTime = -1LL;

		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger, "[{}] MagewellAudioCapturePin::SetStopTime at {}", mLogData.prefix,
		            streamStopTime);
		#endif
	}

protected:
	class audio_capture
	{
	public:
		audio_capture(magewell_audio_capture_pin* pin, HCHANNEL hChannel);
		~audio_capture();

	private:
		log_data mLogData;
		magewell_audio_capture_pin* pin;
		HANDLE mEvent;
	};

	int GetSamplesPerFrame(const audio_format& format) const
	{
		if (format.matSamples > 0)
		{
			return format.matSamples;
		}
		if (usesProAudio(mFilter->GetDeviceType()))
		{
			return MWCAP_AUDIO_SAMPLES_PER_FRAME;
		}
		return usbAudioSamplesPerFrame;
	}

	// Common - temp 
	HNOTIFY mNotify;
	ULONGLONG mStatusBits = 0;
	HANDLE mNotifyEvent;

	// pro only
	HANDLE mCaptureEvent;
	// true after a frame is captured, as the driver may have queued more frames than it sent notifications for
	bool mMayHaveQueuedFrames{false};
	LONGLONG mLastFrameTimestamp{0};

	double minus_10db{pow(10.0, -10.0 / 20.0)};
	audio_signal mAudioSignal{};
	// last status logged when the driver reported no valid channels
	bool mNoChannelsLogged{false};
	MWCAP_AUDIO_SIGNAL_STATUS mNoChannelsStatus{};
	HDMI_AUDIO_INFOFRAME_PAYLOAD mNoChannelsInfo{};
	BYTE mFrameBuffer[maxFrameLengthInBytes];
	// usb only
	uint64_t mFrameBufferLen{0}; // reportedly always be 480 samples (so 1920 bytes)
	// IEC61937 processing
	uint32_t mBitstreamDetectionWindowLength{std::numeric_limits<uint32_t>::max()};
	uint16_t mDataBurstFrameCount{0};
	uint64_t mSinceCodecChange{0};
	BYTE mCompressedBuffer[maxFrameLengthInBytes];
	iec61937_parser mParser;
	// HBR relabelled as 24 bit LPCM by an HDMI matrix, see docs/hbr-over-lpcm-plan.md
	hbr_line_decoder mHbrDecoder;
	// false until the first eligible frame after a reset of the decoder
	bool mHbrActive{false};
	hbr_status_tracker mHbrStatus;
	// turns the MAT an Apple TV sends for Atmos into PCM
	mat_pcm_decoder mMatDecoder;
	// bursts in a row it could not decode
	int mMatFailures{0};
	// false until the first burst after something else
	bool mMatActive{false};
	// for the log
	int mMatBursts{0};
	uint32_t mMatUnusedFields{0};
	void LogMatStats();
	#ifndef NO_LOGGING
	// what the card provides, to the log
	void ReportFrame(bool notified);
	audio_frame_report mFrameReport;
	MWCAP_AUDIO_SIGNAL_STATUS mReportedStatus{};
	#endif
	// the player would not take this layout so 7.1 is used until another is chosen, 7.1 for none
	speaker_layout mRefusedLayout{SPEAKERS_7_1};
	// what the card reports, LoadSignal can replace wChannelValid
	bool mNoChannels{false};
	// why no audio is delivered, empty while it is
	std::string mStatusNote;
	// when the audio was lost (GetTickCount64), 0 while frames arrive
	uint64_t mLostSince{0};
	// the signal last published while there was no audio
	MWCAP_AUDIO_SIGNAL_STATUS mLostStatus{};
	HDMI_AUDIO_INFOFRAME_PAYLOAD mLostInfo{};
	std::unique_ptr<audio_capture> mAudioCapture;
	captured_frame mCapturedFrame{};

	#ifdef RECORD_RAW
	char mRawFileName[MAX_PATH];
	FILE* mRawFile;
	#endif
	#ifdef RECORD_ENCODED
	char mEncodedInFileName[MAX_PATH];
	FILE* mEncodedInFile;
	char mEncodedOutFileName[MAX_PATH];
	FILE* mEncodedOutFile;
	#endif
	// TODO remove after SDK bug is fixed
	codec mDetectedCodec{PCM};
	bool mProbeOnTimer{false};

	static void CaptureFrame(const BYTE* pbFrame, int cbFrame, UINT64 u64TimeStamp, void* pParam);

	void LoadFormat(audio_format* audioFormat, const audio_signal* audioSignal) const;
	HRESULT LoadSignal(HCHANNEL* hChannel);
	HRESULT DoChangeMediaType(const CMediaType* pmt, const audio_format* newAudioFormat);
	void StopCapture();
	bool OnBitstreamParsed(HRESULT res, audio_format* newAudioFormat);
	// returns true if there is PCM to deliver, newAudioFormat describes it then
	bool DecodeMatPcm(audio_format* newAudioFormat);
	void ResetHbr();
	// replaces the output format in the status with the reason no audio is delivered, about 22 characters fit on the
	// property page
	void PublishStatusNote(const std::string& note);
	// call for each failed attempt to get audio, reports it once it has lasted for a second
	void OnAudioLost(const std::string& reason);
	// call when audio is about to be delivered, restores the status if it was showing a reason
	void OnAudioDelivered();
	const char* LostSignalReason() const { return mNoChannels ? "No channels (HBR?)" : "No audio signal"; }
	// sends the state for automations, call with what an mHbrStatus function returned
	void PublishHbrState(bool changed);
	bool ProposeBuffers(ALLOCATOR_PROPERTIES* pProperties) override;
	void DoThreadDestroy() override;
};
#endif
