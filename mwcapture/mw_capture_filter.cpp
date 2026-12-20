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

#include "mw_capture_filter.h"
#include "mw_video_capture_pin.h"
#include "mw_audio_capture_pin.h"
#include "web_json.h"

#define REG_KEY_BASE L"MWCapture"
#define DEFAULT_METRICS_PORT 9464
// the installer's firewall rule opens this port
#define DEFAULT_WEB_PORT 9474

#if CAPTURE_NAME_SUFFIX == 1
#define LOG_PREFIX_NAME "MagewellTrace"
#define WLOG_PREFIX_NAME L"MagewellTrace"
#elif CAPTURE_NAME_SUFFIX == 2
#define LOG_PREFIX_NAME "MagewellWarn"
#define WLOG_PREFIX_NAME L"MagewellWarn"
#elif defined(_DEBUG)
#define LOG_PREFIX_NAME "MagewellDebug"
#define WLOG_PREFIX_NAME L"MagewellDebug"
#else
#define LOG_PREFIX_NAME "Magewell"
#define WLOG_PREFIX_NAME L"Magewell"
#endif


CUnknown* magewell_capture_filter::CreateInstance(LPUNKNOWN punk, HRESULT* phr)
{
	auto pNewObject = new magewell_capture_filter(punk, phr);

	if (pNewObject == nullptr)
	{
		if (phr)
			*phr = E_OUTOFMEMORY;
	}

	return pNewObject;
}

magewell_capture_filter::magewell_capture_filter(LPUNKNOWN punk, HRESULT* phr) :
	hdmi_capture_filter(WLOG_PREFIX_NAME, punk, phr, CLSID_MWCAPTURE_FILTER, LOG_PREFIX_NAME, REG_KEY_BASE,
	                    DEFAULT_METRICS_PORT, DEFAULT_WEB_PORT)
{
	// Initialise the device and validate that it presents some form of data
	mInited = MWCaptureInitInstance();
	#ifndef NO_LOGGING
	if (!mInited)
	{
		LOG_ERROR(mLogData.logger, "[{}] Unable to init", mLogData.prefix);
	}
	#endif
	CAutoLock lck(&m_cStateLock);
	device_info* diToUse(nullptr);
	int channelCount = MWGetChannelCount();
	// TODO read HKEY_LOCAL_MACHINE L"Software\\mwcapture\\devicepath"
	for (int i = 0; i < channelCount; i++)
	{
		device_info di{};
		MWCAP_CHANNEL_INFO mci;
		MWGetChannelInfoByIndex(i, &mci);
		if (mci.wFamilyID == MW_FAMILY_ID_PRO_CAPTURE)
		{
			di.deviceType = MW_PRO;
			di.serialNo = std::string{ mci.szBoardSerialNo };
			MWCAP_PRO_CAPTURE_INFO info;
			MWGetFamilyInfoByIndex(i, &info, sizeof(MWCAP_PRO_CAPTURE_INFO));
			di.linkSpeed = info.byLinkType;
			di.linkWidth = info.byLinkWidth;
			di.maxPayloadSize = info.wMaxPayloadSize;
			di.maxReadRequestSize = info.wMaxReadRequestSize;
		}
		else if (mci.wFamilyID == MW_FAMILY_ID_ECO_CAPTURE)
		{
			di.deviceType = MW_ECO;
			di.productId = mci.wProductID;
			di.serialNo = std::string{ mci.szBoardSerialNo };
			MWCAP_ECO_CAPTURE_INFO info{};
			const auto infoResult = MWGetFamilyInfoByIndex(i, &info, sizeof(MWCAP_ECO_CAPTURE_INFO));
			di.linkSpeed = info.byLinkType;
			di.linkWidth = info.byLinkWidth;
			di.maxPayloadSize = info.wMaxPayloadSize;
			di.maxReadRequestSize = info.wMaxReadRequestSize;
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger,
				"[{}] {} device {} [channel index: {}, product id: {:#x}, hardware: {}, firmware id: {}, firmware: {:#x} ({}.{}), driver: {:#x} ({}.{}.{}), board index: {}, channel: {}]",
				mLogData.prefix, mci.szProductName, di.serialNo, i, static_cast<int>(mci.wProductID),
				mci.chHardwareVersion, static_cast<int>(mci.byFirmwareID), mci.dwFirmwareVersion,
				mci.dwFirmwareVersion >> 16, mci.dwFirmwareVersion & 0xFFFF, mci.dwDriverVersion,
				mci.dwDriverVersion >> 24, (mci.dwDriverVersion >> 16) & 0xFF, mci.dwDriverVersion & 0xFFFF,
				static_cast<int>(mci.byBoardIndex), static_cast<int>(mci.byChannelIndex));
			if (infoResult == MW_SUCCEEDED)
			{
				LOG_INFO(mLogData.logger,
					"[{}] {} device {} PCIe link: gen {} x{}, max payload {}, max read request {}, memory {} / {} bytes free",
					mLogData.prefix, mci.szProductName, di.serialNo, static_cast<int>(info.byLinkType),
					static_cast<int>(info.byLinkWidth), info.wMaxPayloadSize, info.wMaxReadRequestSize,
					info.cbFreeMemorySize, info.cbTotalMemorySize);
			}
			else
			{
				LOG_WARNING(mLogData.logger, "[{}] Unable to read PCIe link details for {} device {} ({})",
					mLogData.prefix, mci.szProductName, di.serialNo, static_cast<int>(infoResult));
			}
			#endif
		}
		else if (mci.wFamilyID == MW_FAMILY_ID_USB_CAPTURE)
		{
			if (0 == strcmp(mci.szProductName, "USB Capture HDMI 4K+"))
			{
				di.deviceType = MW_USB_PLUS;
			}
			else if (0 == strcmp(mci.szProductName, "USB Capture HDMI 4K Pro"))
			{
				di.deviceType = MW_USB_PRO;
			}
			else
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger, "[{}] Ignoring unknown USB device type {} with serial no {}",
					mLogData.prefix, mci.szProductName, di.serialNo);
				#endif
				continue;
			}
			di.serialNo = std::string{ mci.szBoardSerialNo };
			// TODO use MWCAP_DEVICE_NAME_MODE and MWUSBGetDeviceNameMode mode?
			MWCAP_USB_CAPTURE_INFO info{};
			const auto infoResult = MWGetFamilyInfoByIndex(i, &info, sizeof(MWCAP_USB_CAPTURE_INFO));
			di.linkSpeed = info.byUSBSpeed;
			#ifndef NO_LOGGING
			if (infoResult == MW_SUCCEEDED)
			{
				LOG_INFO(mLogData.logger,
					"[{}] {} device {} USB link: {} (raw: {}), memory {} / {} bytes free", mLogData.prefix,
					mci.szProductName, di.serialNo, usbSpeedName(info.byUSBSpeed),
					static_cast<int>(info.byUSBSpeed), info.cbFreeMemorySize, info.cbTotalMemorySize);
			}
			else
			{
				LOG_WARNING(mLogData.logger, "[{}] Unable to read USB link details for {} device {} ({})",
					mLogData.prefix, mci.szProductName, di.serialNo, static_cast<int>(infoResult));
			}
			#endif
		}
		else
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Ignoring {} device with serial no {} from unknown family {}",
				mLogData.prefix, mci.szProductName, mci.szBoardSerialNo, static_cast<int>(mci.wFamilyID));
			#endif
			continue;
		}

		MWGetDevicePath(i, di.devicePath);
		di.hChannel = MWOpenChannelByPath(di.devicePath);
		if (di.hChannel == nullptr)
		{
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Unable to open channel on {} device {} at path {}, ignoring",
				mLogData.prefix,
				devicetype_to_name(di.deviceType), di.serialNo, std::wstring{ di.devicePath });
			#endif
			continue;
		}
		DWORD videoInputTypeCount = 0;
		if (MW_SUCCEEDED != MWGetVideoInputSourceArray(di.hChannel, nullptr, &videoInputTypeCount))
		{
			MWCloseChannel(di.hChannel);
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger, "[{}] Unable to detect video inputs on {} device {} at path {}, ignoring",
				mLogData.prefix,
				devicetype_to_name(di.deviceType), di.serialNo, std::wstring{ di.devicePath });
			#endif
			continue;
		}
		DWORD videoInputTypes[16] = { 0 };
		if (MW_SUCCEEDED != MWGetVideoInputSourceArray(di.hChannel, videoInputTypes, &videoInputTypeCount))
		{
			MWCloseChannel(di.hChannel);
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger,
				"[{}] Unable to load supported video input types on {} device {} at path {}, ignoring",
				mLogData.prefix,
				devicetype_to_name(di.deviceType), di.serialNo, std::wstring{ di.devicePath });
			#endif
			continue;
		}
		bool hdmiFound = false;
		for (auto j = 0; j < videoInputTypeCount && !hdmiFound; j++)
		{
			if (INPUT_TYPE(videoInputTypes[j]) == MWCAP_VIDEO_INPUT_TYPE_HDMI)
			{
				#ifndef NO_LOGGING
				LOG_WARNING(mLogData.logger,
					"[{}] Found HDMI input at position {} on {} device {} at path {}, ignoring",
					mLogData.prefix,
					j, devicetype_to_name(di.deviceType), di.serialNo, std::wstring{ di.devicePath });
				#endif
				hdmiFound = true;
			}
		}
		if (!hdmiFound)
		{
			MWCloseChannel(di.hChannel);
			#ifndef NO_LOGGING
			LOG_WARNING(mLogData.logger,
				"[{}] Found device but no HDMI input available on {} device {} at path {}, ignoring",
				mLogData.prefix,
				devicetype_to_name(di.deviceType), di.serialNo, std::wstring{ di.devicePath });
			#endif
			continue;
		}

		// TODO match against targetPath
		if (diToUse == nullptr) // && di.devicePath == targetPath || targetPath == nullptr
		{
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Filter will use {} device {} at path {}", mLogData.prefix,
				devicetype_to_name(di.deviceType),
				di.serialNo, std::wstring{ di.devicePath });
			if (isUsb(di.deviceType))
			{
				// the speed cap set in the USB Capture Utility, the card will not use a faster link than this
				uint8_t currentMax{0};
				uint8_t speeds[8]{};
				int speedCount{0};
				const auto menuResult = MWUSBGetMaxSpeedMenu(di.hChannel, &currentMax, speeds, &speedCount);
				if (menuResult == MW_SUCCEEDED)
				{
					std::string allowed;
					for (int s = 0; s < std::min(speedCount, 8); ++s)
					{
						if (s != 0) allowed += ", ";
						allowed += std::format("{} (raw: {})", usbSpeedName(speeds[s]), static_cast<int>(speeds[s]));
					}
					LOG_INFO(mLogData.logger, "[{}] USB max speed setting: {} (raw: {}), available [{}]",
						mLogData.prefix, usbSpeedName(currentMax), static_cast<int>(currentMax), allowed);
				}
				else
				{
					LOG_WARNING(mLogData.logger, "[{}] Unable to read the USB max speed setting ({})",
						mLogData.prefix, static_cast<int>(menuResult));
				}
			}
			#endif

			diToUse = &di;
			MWGetDevicePath(i, mDeviceInfo.devicePath);
			mDeviceInfo.serialNo += diToUse->serialNo;
			mDeviceInfo.deviceType = diToUse->deviceType;
			mDeviceInfo.hChannel = diToUse->hChannel;
			mDeviceInfo.linkSpeed = diToUse->linkSpeed;
			mDeviceInfo.linkWidth = diToUse->linkWidth;
			mDeviceInfo.maxPayloadSize = diToUse->maxPayloadSize;
			mDeviceInfo.maxReadRequestSize = diToUse->maxReadRequestSize;
			mDeviceInfo.productId = diToUse->productId;
			SnapHardwareDetails();
		}
		else
		{
			#ifndef NO_LOGGING
			LOG_INFO(mLogData.logger, "[{}] Ignoring usable {} device {} at path {}", mLogData.prefix,
				devicetype_to_name(di.deviceType),
				di.serialNo, std::wstring{ di.devicePath });
			#endif

			MWCloseChannel(di.hChannel);
			di.hChannel = nullptr;
		}
	}


	if (diToUse == nullptr)
	{
		#ifndef NO_LOGGING
		LOG_ERROR(mLogData.logger, "No valid channels found");
		#endif

		// TODO throw
	}
	else
	{
		magewell_capture_filter::OnDeviceUpdated();
	}

	if (mDeviceInfo.deviceType == MW_ECO && mDeviceInfo.hChannel != nullptr)
	{
		// at the signal's size if there is one, the pins choose their formats from the result
		MWCAP_VIDEO_SIGNAL_STATUS signal{};
		const auto locked = MW_SUCCEEDED == MWGetVideoSignalStatus(mDeviceInfo.hChannel, &signal)
			&& signal.state == MWCAP_VIDEO_SIGNAL_LOCKED && signal.cx > 0 && signal.cy > 0;
		mEcoFourccs = ProbeEcoFourccs(locked ? signal.cx : 1920, locked ? signal.cy : 1080);
	}

	mClock = new MWReferenceClock(phr, mDeviceInfo.hChannel, hasDeviceClock(mDeviceInfo.deviceType));
	mClock->AddRef();

	auto vp = new magewell_video_capture_pin(phr, this, false);
	vp->UpdateFrameWriterStrategy();
	vp = new magewell_video_capture_pin(phr, this, true);
	vp->UpdateFrameWriterStrategy();

	if (mAudioCaptureEnabled)
	{
		new magewell_audio_capture_pin(phr, this, false);
		new magewell_audio_capture_pin(phr, this, true);
	}

	StartWebApi();
}

std::vector<DWORD> magewell_capture_filter::ProbeEcoFourccs(int cx, int cy)
{
	const auto hChannel = mDeviceInfo.hChannel;
	auto tryStart = [hChannel, cx, cy](DWORD fourcc)
	{
		const auto ev = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		MWCAP_VIDEO_ECO_CAPTURE_OPEN open{
			.hEvent = ev,
			.dwFOURCC = fourcc,
			.cx = static_cast<WORD>(cx),
			.cy = static_cast<WORD>(cy),
			.llFrameDuration = -1
		};
		const auto result = MWStartVideoEcoCapture(hChannel, &open);
		if (result == MW_SUCCEEDED)
		{
			MWStopVideoEcoCapture(hChannel);
		}
		CloseHandle(ev);
		return result;
	};

	std::vector<DWORD> supported;
	#ifndef NO_LOGGING
	std::string accepted;
	std::string refused;
	#endif
	for (const auto& format : ecoCandidateFormats)
	{
		const auto result = tryStart(format.fourcc);
		if (result == MW_SUCCEEDED)
		{
			supported.push_back(format.fourcc);
		}
		#ifndef NO_LOGGING
		auto& to = result == MW_SUCCEEDED ? accepted : refused;
		if (!to.empty()) to += ", ";
		to += result == MW_SUCCEEDED ? format.name : std::format("{} ({})", format.name, static_cast<int>(result));
		#endif
	}
	// a fourcc that no card can capture, if this is accepted then starting a capture does not check the format
	const auto control = tryStart(NA.fourcc);

	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Eco format probe at {}x{} [accepted: {}] [refused: {}] [invalid fourcc: {}]",
	         mLogData.prefix, cx, cy, accepted, refused,
	         control == MW_SUCCEEDED ? "accepted" : std::format("refused ({})", static_cast<int>(control)));
	#endif

	if (control == MW_SUCCEEDED || supported.empty())
	{
		#ifndef NO_LOGGING
		LOG_WARNING(mLogData.logger,
		            "[{}] Eco format probe cannot tell which formats the card captures, assuming it captures all of them",
		            mLogData.prefix);
		#endif
		supported.clear();
	}
	return supported;
}

void magewell_capture_filter::ProbeEcoFrames(const MWCAP_VIDEO_SIGNAL_STATUS& signal, int bitDepth, int pixelEncoding)
{
	#if CAPTURE_NAME_SUFFIX == 1 && !defined(NO_LOGGING)
	if (mDeviceInfo.deviceType != MW_ECO || signal.state != MWCAP_VIDEO_SIGNAL_LOCKED || signal.cx <= 0
		|| signal.cy <= 0)
	{
		return;
	}
	const auto signature = std::format("{}x{} interval {} {}-bit encoding {} colour {} quant {}", signal.cx, signal.cy,
	                                   signal.dwFrameDuration, bitDepth, pixelEncoding,
	                                   static_cast<int>(signal.colorFormat), static_cast<int>(signal.quantRange));
	if (!mEcoProbedSignals.insert(signature).second)
	{
		return;
	}
	const auto hChannel = mDeviceInfo.hChannel;
	// long enough for a couple of frames to land
	const DWORD timeoutMs = static_cast<DWORD>(std::max<LONGLONG>(signal.dwFrameDuration, 166667) * 3 / 10000 + 50);
	LOG_INFO(mLogData.logger, "[{}] Eco frame probe starting for [{}], waiting up to {}ms per format", mLogData.prefix,
	         signature, timeoutMs);

	std::string delivered;
	std::string noFrame;
	std::string refused;
	auto append = [](std::string& to, const std::string& v)
	{
		if (!to.empty()) to += ", ";
		to += v;
	};
	for (const auto& format : ecoCandidateFormats)
	{
		DWORD stride;
		DWORD imageSize;
		format.GetImageDimensions(signal.cx, signal.cy, &stride, &imageSize);

		const auto ev = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		MWCAP_VIDEO_ECO_CAPTURE_OPEN open{
			.hEvent = ev,
			.dwFOURCC = format.fourcc,
			.cx = static_cast<WORD>(signal.cx),
			.cy = static_cast<WORD>(signal.cy),
			.llFrameDuration = -1
		};
		const auto started = MWStartVideoEcoCapture(hChannel, &open);
		if (started != MW_SUCCEEDED)
		{
			LOG_INFO(mLogData.logger, "[{}] Eco frame probe {}: start refused ({})", mLogData.prefix, format.name,
			         static_cast<int>(started));
			append(refused, format.name);
			CloseHandle(ev);
			continue;
		}

		MWCAP_VIDEO_ECO_CAPTURE_FRAME frame{};
		frame.pvFrame = _aligned_malloc(imageSize, 4096);
		frame.cbFrame = imageSize;
		frame.cbStride = stride;
		frame.bBottomUp = FALSE;
		frame.deinterlaceMode = MWCAP_VIDEO_DEINTERLACE_BLEND;
		frame.pvContext = &frame;
		const auto queued = frame.pvFrame != nullptr ? MWCaptureSetVideoEcoFrame(hChannel, &frame) : MW_FAILED;

		const auto t0 = std::chrono::steady_clock::now();
		MWCAP_VIDEO_ECO_CAPTURE_STATUS status{};
		bool arrived = false;
		while (queued == MW_SUCCEEDED && !arrived)
		{
			const auto elapsed = static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - t0).count());
			if (elapsed >= timeoutMs || WaitForSingleObject(ev, timeoutMs - elapsed) != WAIT_OBJECT_0)
			{
				break;
			}
			arrived = MW_SUCCEEDED == MWGetVideoEcoCaptureStatus(hChannel, &status) && status.pvFrame != nullptr;
		}
		LONGLONG deviceTime{0};
		MWGetDeviceTime(hChannel, &deviceTime);
		const auto waitedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
		MWStopVideoEcoCapture(hChannel);
		_aligned_free(frame.pvFrame);
		CloseHandle(ev);

		if (arrived)
		{
			LOG_INFO(mLogData.logger,
			         "[{}] Eco frame probe {}: frame after {:.1f}ms [buffer: {} bytes, stride {}, timestamp: {}, device time: {}, device time - timestamp: {}]",
			         mLogData.prefix, format.name, waitedMs, imageSize, stride, status.llTimestamp, deviceTime,
			         deviceTime - status.llTimestamp);
			append(delivered, format.name);
		}
		else
		{
			LOG_INFO(mLogData.logger, "[{}] Eco frame probe {}: started but no frame after {:.1f}ms (queue result {})",
			         mLogData.prefix, format.name, waitedMs, static_cast<int>(queued));
			append(noFrame, format.name);
		}
	}
	LOG_WARNING(mLogData.logger, "[{}] Eco frame probe for [{}] [delivered: {}] [no frame: {}] [refused: {}]",
	            mLogData.prefix, signature, delivered, noFrame, refused);
	#endif
}

std::string magewell_capture_filter::GetWebId() const
{
	auto serial = web_json::slug(mDeviceInfo.serialNo);
	std::erase(serial, '_');
	return serial.empty() ? "magewell" : "magewell-" + serial;
}

std::string magewell_capture_filter::GetWebName() const
{
	switch (mDeviceInfo.deviceType)
	{
	case MW_PRO: return "Magewell Pro Capture";
	case MW_USB_PRO: return "Magewell USB Capture 4K Pro";
	case MW_USB_PLUS: return "Magewell USB Capture 4K+";
	case MW_ECO: return "Magewell Eco Capture";
	default: return "Magewell";
	}
}

magewell_capture_filter::~magewell_capture_filter()
{
	#ifndef NO_LOGGING
	// a host may kill the thread if teardown is slow (JRiver allows 2s), so time each step
	const auto t0 = std::chrono::steady_clock::now();
	auto elapsed = [t0] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
	LOG_INFO(mLogData.logger, "[{}] Tearing down filter", mLogData.prefix);
	#endif
	StopWebApi();
	// the pins (pinned buffers) and the clock (device time) use the channel so must go before it is closed
	ReleasePinsAndClock();
	if (mDeviceInfo.hChannel)
	{
		MWCloseChannel(mDeviceInfo.hChannel);
		mDeviceInfo.hChannel = nullptr;
	}
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] Channel closed at {:.1f}ms", mLogData.prefix, elapsed());
	#endif
	if (mInited)
	{
		MWCaptureExitInstance();
	}
	#ifndef NO_LOGGING
	LOG_INFO(mLogData.logger, "[{}] SDK released at {:.1f}ms", mLogData.prefix, elapsed());
	#endif
}

void magewell_capture_filter::SnapHardwareDetails()
{
	if (isPcie(mDeviceInfo.deviceType))
	{
		uint32_t temp;
		MWGetTemperature(mDeviceInfo.hChannel, &temp);
		mDeviceInfo.temperature = temp;
	}
	else if (mDeviceInfo.deviceType == MW_USB_PLUS)
	{
		int16_t temp;
		MWUSBGetCoreTemperature(mDeviceInfo.hChannel, &temp);
		mDeviceInfo.temperature = temp;
	}
	else if (mDeviceInfo.deviceType == MW_USB_PRO)
	{
		int16_t val;
		MWUSBGetCoreTemperature(mDeviceInfo.hChannel, &val);
		mDeviceInfo.temperature = val;
		MWUSBGetFanSpeed(mDeviceInfo.hChannel, &val);
		mDeviceInfo.fanSpeed = val;
	}
}

void magewell_capture_filter::OnVideoSignalLoaded(video_signal* vs)
{
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	mVideoInputStatus.inX = vs->signalStatus.cx;
	mVideoInputStatus.inY = vs->signalStatus.cy;
	mVideoInputStatus.inAspectX = vs->signalStatus.nAspectX;
	mVideoInputStatus.inAspectY = vs->signalStatus.nAspectY;
	mVideoInputStatus.inFps = vs->signalStatus.dwFrameDuration > 0
		? static_cast<double>(dshowTicksPerSecond) / vs->signalStatus.dwFrameDuration
		: 0.0;
	mVideoInputStatus.inFrameDuration = vs->signalStatus.dwFrameDuration;
	mVideoInputStatus.inTotalX = vs->signalStatus.cxTotal;
	mVideoInputStatus.inTotalY = vs->signalStatus.cyTotal;
	mVideoInputStatus.inPixelClockMhz = vs->signalStatus.cxTotal * static_cast<double>(vs->signalStatus.cyTotal)
		* mVideoInputStatus.inFps / 1000000.0;

	switch (vs->signalStatus.state)
	{
	case MWCAP_VIDEO_SIGNAL_NONE:
		mVideoInputStatus.signalStatus = "No Signal";
		break;
	case MWCAP_VIDEO_SIGNAL_UNSUPPORTED:
		mVideoInputStatus.signalStatus = "Unsupported Signal";
		break;
	case MWCAP_VIDEO_SIGNAL_LOCKING:
		mVideoInputStatus.signalStatus = "Locking";
		break;
	case MWCAP_VIDEO_SIGNAL_LOCKED:
		mVideoInputStatus.signalStatus = "Locked";
		break;
	}

	switch (vs->signalStatus.colorFormat)
	{
	case MWCAP_VIDEO_COLOR_FORMAT_UNKNOWN:
		mVideoInputStatus.inColourFormat = "?";
		break;
	case MWCAP_VIDEO_COLOR_FORMAT_RGB:
		mVideoInputStatus.inColourFormat = "RGB";
		break;
	case MWCAP_VIDEO_COLOR_FORMAT_YUV601:
		mVideoInputStatus.inColourFormat = "REC601";
		break;
	case MWCAP_VIDEO_COLOR_FORMAT_YUV709:
		mVideoInputStatus.inColourFormat = "REC709";
		break;
	case MWCAP_VIDEO_COLOR_FORMAT_YUV2020:
		mVideoInputStatus.inColourFormat = "BT2020";
		break;
	case MWCAP_VIDEO_COLOR_FORMAT_YUV2020C:
		mVideoInputStatus.inColourFormat = "BT2020C";
		break;
	}

	switch (vs->signalStatus.quantRange)
	{
	case MWCAP_VIDEO_QUANTIZATION_UNKNOWN:
		mVideoInputStatus.inQuantisation = "?";
		break;
	case MWCAP_VIDEO_QUANTIZATION_LIMITED:
		mVideoInputStatus.inQuantisation = "Limited";
		break;
	case MWCAP_VIDEO_QUANTIZATION_FULL:
		mVideoInputStatus.inQuantisation = "Full";
		break;
	}

	switch (vs->signalStatus.satRange)
	{
	case MWCAP_VIDEO_SATURATION_UNKNOWN:
		mVideoInputStatus.inSaturation = "?";
		break;
	case MWCAP_VIDEO_SATURATION_LIMITED:
		mVideoInputStatus.inSaturation = "Limited";
		break;
	case MWCAP_VIDEO_SATURATION_FULL:
		mVideoInputStatus.inSaturation = "Full";
		break;
	case MWCAP_VIDEO_SATURATION_EXTENDED_GAMUT:
		mVideoInputStatus.inSaturation = "Extended";
		break;
	}

	mVideoInputStatus.validSignal = vs->inputStatus.bValid;
	mVideoInputStatus.inBitDepth = vs->inputStatus.hdmiStatus.byBitDepth;

	switch (vs->inputStatus.hdmiStatus.pixelEncoding)
	{
	case HDMI_ENCODING_YUV_420:
		mVideoInputStatus.inPixelLayout = "YUV 4:2:0";
		break;
	case HDMI_ENCODING_YUV_422:
		mVideoInputStatus.inPixelLayout = "YUV 4:2:2";
		break;
	case HDMI_ENCODING_YUV_444:
		mVideoInputStatus.inPixelLayout = "YUV 4:4:4";
		break;
	case HDMI_ENCODING_RGB_444:
		mVideoInputStatus.inPixelLayout = "RGB 4:4:4";
		break;
	}

	PublishVideoSignalMetrics();

	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mVideoInputStatus);
	}
}

void magewell_capture_filter::OnAudioSignalLoaded(audio_signal* as)
{
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	// TODO always false, is it a bug in SDK?
	// mStatusInfo.audioInStatus = as->signalStatus.bChannelStatusValid;
	mAudioInputStatus.audioInStatus = as->signalStatus.cBitsPerSample > 0;
	mAudioInputStatus.audioInIsPcm = as->signalStatus.bLPCM;
	mAudioInputStatus.audioInBitDepth = as->signalStatus.cBitsPerSample;
	mAudioInputStatus.audioInFs = as->signalStatus.dwSampleRate;
	mAudioInputStatus.audioInChannelPairs = as->signalStatus.wChannelValid;
	mAudioInputStatus.audioInChannelMap = as->audioInfo.byChannelAllocation;
	mAudioInputStatus.audioInLfeLevel = as->audioInfo.byLFEPlaybackLevel;

	PublishAudioSignalMetrics();

	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mAudioInputStatus);
	}
}

void magewell_capture_filter::OnHbrStateChanged(hbr_audio_state state, uint32_t attempt, audio_signal* as)
{
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	mAudioInputStatus.hbrState = state;
	mAudioInputStatus.hbrAttempt = attempt;
	OnAudioSignalLoaded(as);
}

void magewell_capture_filter::OnDeviceUpdated()
{
	std::lock_guard infoCallbackLock{mInfoCallbackLock};
	auto oldDesc = mDeviceStatus.deviceDesc;

	mDeviceStatus.deviceDesc = devicetype_to_name(mDeviceInfo.deviceType);
	mDeviceStatus.deviceDesc += " [";
	mDeviceStatus.deviceDesc += mDeviceInfo.serialNo;
	mDeviceStatus.deviceDesc += "]";
	mDeviceStatus.temperature = mDeviceInfo.temperature / 10.0;
	mDeviceStatus.linkSpeed = mDeviceInfo.linkSpeed;
	mDeviceStatus.fanSpeed = mDeviceInfo.fanSpeed;
	if (isPcie(mDeviceInfo.deviceType))
	{
		mDeviceStatus.linkWidth = mDeviceInfo.linkWidth;
		mDeviceStatus.maxReadRequestSize = mDeviceInfo.maxReadRequestSize;
		mDeviceStatus.maxPayloadSize = mDeviceInfo.maxPayloadSize;
	}
	else
	{
		mDeviceStatus.protocol = USB;
	}
	mDeviceStatus.bandwidth = GetCaptureBandwidth();

	#ifndef NO_LOGGING
	if (oldDesc != mDeviceStatus.deviceDesc)
	{
		LOG_INFO(mLogData.logger, "[{}] Recorded device description: {}", mLogData.prefix, mDeviceStatus.deviceDesc);
	}
	#endif

	for (auto* cb : InfoCallbacks())
	{
		cb->Reload(&mDeviceStatus);
	}
}

HCHANNEL magewell_capture_filter::GetChannelHandle() const
{
	return mDeviceInfo.hChannel;
}

device_type magewell_capture_filter::GetDeviceType() const
{
	return mDeviceInfo.deviceType;
}

double magewell_capture_filter::GetCaptureBandwidth() const
{
	if (mDeviceInfo.deviceType == MW_ECO)
	{
		return ecoCaptureBandwidth(mDeviceInfo.productId, mDeviceInfo.linkSpeed, mDeviceInfo.linkWidth);
	}
	return isPcie(mDeviceInfo.deviceType)
		       ? pcieCaptureBandwidth(mDeviceInfo.linkSpeed, mDeviceInfo.linkWidth)
		       : usbCaptureBandwidth(mDeviceInfo.linkSpeed);
}
