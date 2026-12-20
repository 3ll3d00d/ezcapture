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
#ifndef DOMAIN_HEADER
#define DOMAIN_HEADER

#define NOMINMAX // quill does not compile without this

#include <string>
#include <array>
#include <map>
#include <optional>
#include <cmath>     // std::lround
#include <chrono>
#include "metric.h"

#define BACKOFF Sleep(20)
#define SHORT_BACKOFF Sleep(1)

#define TO_4CC(ch0, ch1, ch2, ch3)                              \
                ((DWORD)(BYTE)(ch0) | ((DWORD)(BYTE)(ch1) << 8) |   \
                ((DWORD)(BYTE)(ch2) << 16) | ((DWORD)(BYTE)(ch3) << 24 ))

inline constexpr auto not_present = 1024;
inline constexpr LONGLONG dshowTicksPerSecond = 10LL * 1000 * 1000; // 100ns
inline constexpr auto unity = 1.0;

#define ROOT_REG_KEY L"Software\\3ll3d00d\\"

enum device_type : uint8_t
{
	MW_USB_PLUS,
	MW_USB_PRO,
	MW_PRO,
	BM_DECKLINK,
	MW_ECO
};

inline const char* devicetype_to_name(device_type e)
{
	switch (e)
	{
	case MW_USB_PLUS: return "USB_PLUS";
	case MW_USB_PRO: return "USB_PRO";
	case MW_PRO: return "PRO";
	case BM_DECKLINK: return "BM";
	case MW_ECO: return "ECO";
	default: return "unknown";
	}
}

enum colour_format :std::uint8_t
{
	COLOUR_FORMAT_UNKNOWN = 0, ///<unknown color format
	RGB = 1, ///<RGB
	REC601 = 2, ///<REC601
	REC709 = 3, ///<REC709
	BT2020 = 4, ///<BT2020
	BT2020C = 5, ///<BT2020C
	P3D65 = 6 ///<P3D65
};

enum pixel_encoding :std::uint8_t
{
	RGB_444 = 0, ///<RGB444
	YUV_422 = 1, ///<YUV422
	YUV_444 = 2, ///<YUV444
	YUV_420 = 3 ///<YUV420
};

enum quantisation_range : std::uint8_t
{
	QUANTISATION_UNKNOWN = 0x00, ///<the default quantisation range
	QUANTISATION_FULL = 0x01,
	///<Full range, which has 8-bit data. The black-white color range is 0-255/1023/4095/65535.
	QUANTISATION_LIMITED = 0x02
	///<Limited range, which has 8-bit data. The black-white color range is 16/64/256/4096-235(240)/940(960)/3760(3840)/60160(61440).
};

enum saturation_range : std::uint8_t
{
	SATURATION_UNKNOWN = 0x00, ///<The default saturation range
	SATURATION_FULL = 0x01, ///<Full range, which has 8-bit data. The black-white color range is 0-255/1023/4095/65535
	SATURATION_LIMITED = 0x02,
	///<Limited range, which has 8-bit data. The black-white color range is 16/64/256/4096-235(240)/940(960)/3760(3840)/60160(61440)
	EXTENDED_GAMUT = 0x03
	///<Extended range, which has 8-bit data. The black-white color range is 1/4/16/256-254/1019/4079/65279
};

struct pixel_format
{
	enum format:uint8_t
	{
		NV12,
		NV16,
		P010,
		P210,
		AYUV,
		BGR24,
		BGR10,
		RGB48,
		YUV2,
		YUY2,
		UYVY,
		YV16,
		V210,
		Y210,
		AY10,
		ARGB,
		BGRA,
		RGBA,
		R210,
		R12B,
		R12L,
		R10B,
		R10L,
		FAIL
	};

	pixel_format(format pf, char a, char b, char c, char d, uint8_t pBitDepth, uint8_t pBitsPerPixel, bool pRgb,
	             pixel_encoding pPixelEncoding, DWORD pByteAlignment = 2)
	{
		format = pf;
		fourcc = TO_4CC(a, b, c, d);
		bitDepth = pBitDepth;
		bitsPerPixel = pBitsPerPixel;
		name = std::string{a, b, c, d};
		rgb = pRgb;
		byteAlignment = pByteAlignment;
		subsampling = pPixelEncoding;
	}

	format format;
	DWORD fourcc;
	uint8_t bitDepth;
	uint8_t bitsPerPixel;
	std::string name;
	bool rgb;
	DWORD byteAlignment;
	pixel_encoding subsampling;

	void GetImageDimensions(int cx, int cy, DWORD* rowBytes, DWORD* imageBytes) const
	{
		DWORD cbLine;
		switch (format)
		{
		case R210:
		case AY10:
		case R10B:
		case R10L:
			cbLine = (cx + 63) / 64 * 256;
			break;
		case V210:
			cbLine = (cx + 47) / 48 * 128;
			break;
		case YUV2:
		case YUY2:
		case UYVY:
		case P010:
		case P210:
		case Y210:
			cbLine = cx * 2;
			break;
		case BGR24:
			cbLine = cx * 3;
			break;
		case NV16:
		case YV16:
		case NV12:
			cbLine = cx;
			break;
		case AYUV:
		case BGR10:
		case ARGB:
		case BGRA:
		case RGBA:
			cbLine = cx * 4;
			break;
		case RGB48:
			cbLine = cx * 6;
			break;
		case R12B:
		case R12L:
		default: // NOLINT(clang-diagnostic-covered-switch-default)
			cbLine = cx * bitsPerPixel / 8;
		}

		*rowBytes = (cbLine + byteAlignment - 1) & ~(byteAlignment - 1);
		*imageBytes = *rowBytes * cy;

		if (format == NV12 || format == P010)
		{
			*imageBytes = *imageBytes * 3 / 2;
		}
		else if (format == YV16 || format == NV16 || format == P210 || format == Y210)
		{
			*imageBytes = *imageBytes * 2;
		}
	}

	DWORD GetBiCompression() const
	{
		return rgb ? BI_RGB : fourcc;
	}

	// required to allow use in a std::map
	bool operator<(const pixel_format& rhs) const noexcept
	{
		return this->format < rhs.format;
	}

	bool operator==(const pixel_format& rhs) const noexcept
	{
		return this->format == rhs.format;
	}
};

// Deliberately not inline: pixel_format is not constexpr (std::string) so these are dynamically initialised and
// tables built from them (all_pixel_formats, the mw_domain.h matrices) must be initialised after them. That order is
// only guaranteed within one translation unit and MSVC, with /GL, ran the initialiser of an inline variable from
// another TU after the tables had copied it, so each TU gets its own copy instead.
// magewell
const pixel_format NV12{pixel_format::NV12, 'N', 'V', '1', '2', 8, 12, false, YUV_420};
const pixel_format NV16{pixel_format::NV16, 'N', 'V', '1', '6', 8, 16, false, YUV_422};
const pixel_format P010{pixel_format::P010, 'P', '0', '1', '0', 10, 24, false, YUV_420};
const pixel_format P210{pixel_format::P210, 'P', '2', '1', '0', 10, 32, false, YUV_422};
const pixel_format AYUV{pixel_format::AYUV, 'A', 'Y', 'U', 'V', 8, 32, false, YUV_444};
const pixel_format BGR24{pixel_format::BGR24, 'B', 'G', 'R', ' ', 8, 24, true, RGB_444};
const pixel_format BGR10{pixel_format::BGR10, 'B', 'G', '1', '0', 10, 32, true, RGB_444};
// magewell usb
const pixel_format YUY2{pixel_format::YUY2, 'Y', 'U', 'Y', '2', 8, 16, false, YUV_422};
const pixel_format UYVY{pixel_format::UYVY, 'U', 'Y', 'V', 'Y', 8, 16, false, YUV_422};
const pixel_format Y210{pixel_format::Y210, 'Y', '2', '1', '0', 10, 16, false, YUV_422};
// blackmagic, generally require conversion due to lack of native renderer support
const pixel_format YUV2{pixel_format::YUV2, '2', 'V', 'U', 'Y', 8, 16, false, YUV_422};
const pixel_format V210{pixel_format::V210, 'v', '2', '1', '0', 10, 16, false, YUV_422, 128};
const pixel_format AY10{pixel_format::AY10, 'A', 'y', '1', '0', 10, 32, false, YUV_422, 256};
const pixel_format ARGB{pixel_format::ARGB, 'A', 'R', 'G', 'B', 8, 32, true, RGB_444};
const pixel_format BGRA{pixel_format::BGRA, 'B', 'G', 'R', 'A', 8, 32, true, RGB_444};
const pixel_format RGBA{pixel_format::RGBA, 'R', 'G', 'B', 'A', 8, 32, true, RGB_444};
const pixel_format R210{pixel_format::R210, 'r', '2', '1', '0', 10, 32, false, RGB_444, 256};
const pixel_format R12B{pixel_format::R12B, 'R', '1', '2', 'B', 12, 36, false, RGB_444};
const pixel_format R12L{pixel_format::R12L, 'R', '1', '2', 'L', 12, 36, false, RGB_444};
const pixel_format R10L{pixel_format::R10L, 'R', '1', '0', 'l', 10, 32, false, RGB_444, 256};
const pixel_format R10B{pixel_format::R10B, 'R', '1', '0', 'b', 10, 32, false, RGB_444, 256};
// jrvr
const pixel_format YV16{pixel_format::YV16, 'Y', 'V', '1', '6', 8, 16, false, YUV_422};
const pixel_format RGB48{pixel_format::RGB48, 'R', 'G', 'B', '0', 16, 48, false, RGB_444};
// indicates not supported
const pixel_format NA{pixel_format::FAIL, 'x', 'x', 'x', 'x', 0, 0, false, RGB_444};

const std::array all_pixel_formats = {
	NV12,
	NV16,
	P010,
	P210,
	AYUV,
	BGR24,
	BGR10,
	YUV2,
	YUY2,
	UYVY,
	YV16,
	V210,
	Y210,
	AY10,
	ARGB,
	BGRA,
	RGBA,
	R210,
	R12B,
	R12L,
	R10L,
	R10B,
	RGB48
};

// Estimated usable capture bandwidth of a PCIe link in bytes per second, 0 if unknown. Magewell rate their Gen2 x4
// cards at ~1600MB/s per channel and ~800MB/s in a Gen1 slot, i.e. 80% of the link rate after line encoding.
inline double pcieCaptureBandwidth(int64_t gen, int64_t lanes)
{
	double perLane; // bytes per second after line encoding
	switch (gen)
	{
	case 1:
		perLane = 250e6;
		break;
	case 2:
		perLane = 500e6;
		break;
	case 3:
		perLane = 8e9 / 8 * 128 / 130;
		break;
	case 4:
		perLane = 16e9 / 8 * 128 / 130;
		break;
	default:
		return 0.0;
	}
	return lanes > 0 ? perLane * static_cast<double>(lanes) * 0.8 : 0.0;
}

// Estimated usable capture bandwidth of a USB link in bytes per second, 0 if unknown, using the Magewell USB speed
// values (2 = high speed, 3 = 5Gbps, 4 = 10Gbps). 80% of the link rate after line encoding, USB 2 is ~40MB/s in practice.
inline double usbCaptureBandwidth(int64_t speed)
{
	switch (speed)
	{
	case 2:
		return 40e6;
	case 3:
		return 5e9 / 10 * 0.8;
	case 4:
		return 10e9 / 8 * 128 / 132 * 0.8;
	default:
		return 0.0;
	}
}

// Names a Magewell USB speed value (MWCAP_USB_SPEED_TYPE, 1 = full speed .. 4 = 10Gbps Gen 2), the SDK defines nothing
// faster than Gen 2 so any other value is shown raw. The short form fits the property page.
inline std::string usbSpeedName(int64_t speed, bool shortForm = false)
{
	switch (speed)
	{
	case 1:
		return shortForm ? "12Mbps (USB 1)" : "USB 1.1 Full Speed (12Mbps)";
	case 2:
		return shortForm ? "480Mbps (USB 2)" : "USB 2.0 High Speed (480Mbps)";
	case 3:
		return shortForm ? "5Gbps (Gen 1)" : "USB 3.2 Gen 1 SuperSpeed (5Gbps)";
	case 4:
		return shortForm ? "10Gbps (Gen 2)" : "USB 3.2 Gen 2 SuperSpeed+ (10Gbps)";
	default:
		return "Unknown (" + std::to_string(speed) + ")";
	}
}

// bytes per second transferred when capturing pf at the given size and rate
inline double captureBytesPerSecond(const pixel_format& pf, int cx, int cy, double fps)
{
	DWORD rowBytes;
	DWORD imageBytes;
	pf.GetImageDimensions(cx, cy, &rowBytes, &imageBytes);
	return static_cast<double>(imageBytes) * fps;
}

inline std::optional<pixel_format> findByFourCC(uint32_t fourcc)
{
	const auto match = std::ranges::find_if(all_pixel_formats,
	                                        [&fourcc](const pixel_format& arg) { return arg.fourcc == fourcc; });
	if (match != all_pixel_formats.end())
	{
		return {*match};
	}
	return std::nullopt;
}

enum protocol
{
	PCIE,
	USB
};

struct device_status
{
	protocol protocol{PCIE};
	std::string deviceDesc{};
	double temperature{0.0};
	int16_t fanSpeed{-1};
	int64_t linkSpeed{0};
	int64_t linkWidth{-1};
	int16_t maxPayloadSize{-1};
	int16_t maxReadRequestSize{-1};
	// estimated usable capture bandwidth of the link and what the current capture format uses, bytes per second, 0 if unknown
	double bandwidth{0.0};
	double bandwidthUsed{0.0};
};

struct hdr_meta
{
	double r_primary_x{0.0};
	double r_primary_y{0.0};
	double g_primary_x{0.0};
	double g_primary_y{0.0};
	double b_primary_x{0.0};
	double b_primary_y{0.0};
	double whitepoint_x{0.0};
	double whitepoint_y{0.0};
	double minDML{0.0};
	double maxDML{0.0};
	int maxCLL{0};
	int maxFALL{0};
	int transferFunction{4};

	boolean exists() const
	{
		return
			r_primary_x != 0.0 &&
			r_primary_y != 0.0 &&
			g_primary_x != 0.0 &&
			g_primary_y != 0.0 &&
			b_primary_x != 0.0 &&
			b_primary_y != 0.0 &&
			whitepoint_x != 0.0 &&
			whitepoint_y != 0.0 &&
			minDML != 0.0 &&
			maxDML != 0.0 &&
			maxCLL != 0 &&
			maxFALL != 0;
	}
};

// the speakers that Atmos objects are placed between, the value is the name without the dots
enum speaker_layout : DWORD
{
	SPEAKERS_7_1 = 71,
	SPEAKERS_5_1_4 = 514,
	SPEAKERS_7_1_4 = 714
};

struct speaker_layout_def
{
	speaker_layout id;
	const char* name;
	const char* channels;
	DWORD channelMask;
	WORD channelCount;
};

inline constexpr speaker_layout_def speakerLayouts[]{
	{SPEAKERS_7_1, "7.1", "FL FR FC LFE BL BR SL SR", 0x63F, 8},
	// the order of the bits in the mask: front, back, side (7.1.4 only), top front, top back
	{SPEAKERS_5_1_4, "5.1.4", "5.1.4", 0x2D03F, 10},
	{SPEAKERS_7_1_4, "7.1.4", "7.1.4", 0x2D63F, 12},
};

// the test tones, in dBFS and in seconds for each channel
inline constexpr int defaultToneLevel = -30;
inline constexpr int minToneLevel = -60;
inline constexpr int maxToneLevel = -10;
inline constexpr DWORD defaultToneSeconds = 3;
inline constexpr DWORD minToneSeconds = 1;
inline constexpr DWORD maxToneSeconds = 30;

constexpr bool isValidTone(int level, DWORD seconds)
{
	return level >= minToneLevel && level <= maxToneLevel && seconds >= minToneSeconds && seconds <= maxToneSeconds;
}

// nullptr if there is no such layout
inline const speaker_layout_def* findSpeakerLayout(DWORD id)
{
	for (const auto& l : speakerLayouts)
	{
		if (l.id == id) return &l;
	}
	return nullptr;
}

// Where byte k of a PCM sample comes from in the little endian sample the card provides. The media types for 24 and 32 bit
// PCM are big endian, the one for 16 bit is little endian.
constexpr int pcmSourceByte(int k, int bytesPerSample)
{
	return bytesPerSample > 2 ? bytesPerSample - 1 - k : k;
}

// the peak brightness assumed for HDR that arrives without saying what it is
inline constexpr DWORD defaultAssumedPeakNits = 1000;
inline constexpr DWORD minAssumedPeakNits = 100;
inline constexpr DWORD maxAssumedPeakNits = 10000;

inline bool isValidAssumedPeakNits(DWORD nits)
{
	return nits >= minAssumedPeakNits && nits <= maxAssumedPeakNits;
}

// PQ in BT.2020 mastered to the given peak, for a picture known (or assumed) to be HDR that arrives without an HDR
// InfoFrame, e.g. LLDV. Every field is set as the renderer ignores metadata with any field missing.
inline void loadAssumedPqMeta(hdr_meta* meta, double peakNits)
{
	*meta = {};
	meta->r_primary_x = 0.708;
	meta->r_primary_y = 0.292;
	meta->g_primary_x = 0.170;
	meta->g_primary_y = 0.797;
	meta->b_primary_x = 0.131;
	meta->b_primary_y = 0.046;
	meta->whitepoint_x = 0.3127;
	meta->whitepoint_y = 0.3290;
	meta->minDML = 0.005;
	meta->maxDML = peakNits;
	meta->maxCLL = static_cast<int>(std::lround(peakNits));
	// unknown, but every field must be non zero for the metadata to be sent
	meta->maxFALL = meta->maxCLL;
	meta->transferFunction = 15;
}

enum assumed_hdr : std::uint8_t
{
	ASSUMED_NONE,
	// a deep colour BT.2020 signal, taken to be PQ
	ASSUMED_PQ,
	// 12-bit YCbCr 4:2:2, the format sources use for low latency DV
	ASSUMED_LLDV
};

// For a card that cannot read the Dolby VSIF, decides whether a signal that arrives without an HDR InfoFrame is HDR
// from its format alone. A signal with an HDR InfoFrame is described by that instead. 12-bit YCbCr 4:2:2 is a strong
// sign of LLDV, a deep colour BT.2020 signal is a weaker sign of PQ (BT.2020 SDR exists) so each has its own option.
inline assumed_hdr assumeHdr(bool lldvEnabled, bool pqEnabled, bool hasHdrInfoFrame, bool ycbcr422, int inputBitDepth,
                             colour_format colourFormat)
{
	if (hasHdrInfoFrame)
	{
		return ASSUMED_NONE;
	}
	if (lldvEnabled && ycbcr422 && inputBitDepth == 12)
	{
		return ASSUMED_LLDV;
	}
	if (pqEnabled && inputBitDepth >= 10 && colourFormat == BT2020)
	{
		return ASSUMED_PQ;
	}
	return ASSUMED_NONE;
}

inline const char* to_string(assumed_hdr a)
{
	switch (a)
	{
	case ASSUMED_PQ: return "PQ";
	case ASSUMED_LLDV: return "LLDV";
	default: return "none";
	}
}

inline boolean hdrMetaExists(const hdr_meta* hdrOut)
{
	return
		hdrOut->r_primary_x != 0.0 &&
		hdrOut->r_primary_y != 0.0 &&
		hdrOut->g_primary_x != 0.0 &&
		hdrOut->g_primary_y != 0.0 &&
		hdrOut->b_primary_x != 0.0 &&
		hdrOut->b_primary_y != 0.0 &&
		hdrOut->whitepoint_x != 0.0 &&
		hdrOut->whitepoint_y != 0.0 &&
		hdrOut->minDML != 0.0 &&
		hdrOut->maxDML != 0.0 &&
		hdrOut->maxCLL != 0 &&
		hdrOut->maxFALL != 0;
}

// HDMI HBR audio sent as line code by an HDMI matrix, see docs/hbr-over-lpcm-plan.md
enum class hbr_audio_state : uint8_t
{
	NONE, // ordinary audio, no signal or not decided yet
	NO_CHANNELS, // the card reports no audio channels: unlabelled HBR or no audio at all
	UNUSABLE, // line code that cannot be decoded
	LOCKED // line code that is being decoded
};

struct audio_input_status
{
	bool audioInStatus;
	bool audioInIsPcm;
	unsigned char audioInBitDepth;
	unsigned long audioInFs;
	unsigned short audioInChannelPairs;
	unsigned char audioInChannelMap;
	unsigned char audioInLfeLevel;
	hbr_audio_state hbrState{hbr_audio_state::NONE};
	// goes up by one each time a search ends in UNUSABLE or LOCKED
	uint32_t hbrAttempt{0};
};

struct audio_output_status
{
	std::string audioOutChannelLayout;
	unsigned char audioOutBitDepth{0};
	// empty while no audio is delivered
	std::string audioOutCodec;
	unsigned long audioOutFs{0};
	short audioOutLfeOffset{0};
	int audioOutLfeChannelIndex{-1};
	unsigned short audioOutChannelCount{0};
	uint16_t audioOutDataBurstSize{0};
	// the PCM was decoded from Dolby MAT
	bool audioOutFromMat{false};
	// why no audio is delivered, shown on the property page in place of the codec
	std::string audioOutNote;
};

struct video_input_status
{
	int inX{-1};
	int inY{-1};
	int inAspectX{-1};
	int inAspectY{-1};
	std::string signalStatus;
	std::string inColourFormat;
	std::string inQuantisation;
	std::string inSaturation;
	double inFps{0.0};
	uint64_t inFrameDuration{0};
	int inTotalX{0};
	int inTotalY{0};
	double inPixelClockMhz{0.0};
	int inBitDepth{0};
	std::string inPixelLayout;
	bool validSignal{false};
};

struct video_output_status
{
	int outX{-1};
	int outY{-1};
	int outAspectX{-1};
	int outAspectY{-1};
	std::string outColourFormat;
	std::string outQuantisation;
	std::string outSaturation;
	double outFps{0.0};
	int outBitDepth{0};
	std::string outSubsampling;
	std::string outPixelStructure;
	std::string outTransferFunction;
};

struct display_status
{
	int freq{0};
	std::wstring status;
};

struct latency_stats
{
	std::string name;
	uint64_t min{0};
	double mean{0.0};
	uint64_t max{0};
};

// how much of each frame interval the pin thread spends on a frame, it must stay below the interval or frames drop
struct video_headroom
{
	double intervalMs{0.0};
	double busyMeanMs{0.0};
	double busyMaxMs{0.0};
};

struct hdr_status
{
	bool hdrOn{false};
	double hdrPrimaryRX;
	double hdrPrimaryRY;
	double hdrPrimaryGX;
	double hdrPrimaryGY;
	double hdrPrimaryBX;
	double hdrPrimaryBY;
	double hdrWpX;
	double hdrWpY;
	double hdrMinDML;
	double hdrMaxDML;
	double hdrMaxCLL;
	double hdrMaxFALL;
};

enum dv_state : uint8_t
{
	DV_INACTIVE, // not a signal that could carry the tunnel
	DV_SEARCHING, // 8-bit RGB without an HDR infoframe but no DV header found
	DV_LOCKED,
	DV_NO_METADATA, // locked but no usable metadata so black is output
	DV_REJECTED, // the renderer would not accept P210
	DV_LLDV // low latency DV, an ordinary PQ picture already tone mapped by the source
};

struct dv_status
{
	dv_state state{DV_INACTIVE};
	bool metadataValid{false};
	bool fullRange{false};
	uint8_t colourSpace{0};
	uint16_t sourceMinPq{0};
	uint16_t sourceMaxPq{0};
	bool hasL1{false};
	uint16_t l1MinPq{0};
	uint16_t l1AvgPq{0};
	uint16_t l1MaxPq{0};
	size_t metadataBytes{0};
	size_t packets{0};
	uint64_t frames{0};
	uint64_t rejectedFrames{0};
	uint64_t crcFailedCopies{0};
	uint64_t recoveredPackets{0};
	// LLDV only, from the signal and the Dolby vendor specific InfoFrame
	// true when the card cannot read the VSIF so LLDV is assumed from the signal format
	bool lldvAssumed{false};
	uint8_t lldvBitDepth{0};
	pixel_encoding lldvPixelEncoding{YUV_422};
	bool lldvBacklightMetadata{false};
	uint16_t lldvEffectiveMaxPq{0};
	// the peak sent to the renderer as HDR metadata, from the VSIF or assumed
	double lldvPeakNits{0.0};
	uint8_t lldvAuxRunMode{0};
	uint8_t lldvAuxVersion{0};
	uint8_t lldvAuxDebug{0};
};

struct video_format
{
	colour_format colourFormat{REC709};
	pixel_format pixelFormat{NV12};
	int cx{3840};
	int cy{2160};
	double fps{50.0};
	LONGLONG frameInterval{200000};
	hdr_meta hdrMeta{};
	int aspectX{16};
	int aspectY{9};
	quantisation_range quantisation{QUANTISATION_UNKNOWN};
	saturation_range saturation{SATURATION_UNKNOWN};
	// derived from the above attributes
	std::string colourFormatName{"REC709"};
	DWORD lineLength{0};
	DWORD imageSize{0};
	bool bottomUpDib{true};
	// experimental, the card captures dvCaptureFormat which is decoded as a Dolby Vision RGB tunnel to pixelFormat
	bool dvTunnel{false};
	pixel_format dvCaptureFormat{BGR24};

	void CalculateDimensions()
	{
		pixelFormat.GetImageDimensions(cx, cy, &lineLength, &imageSize);
	}

	long CalcRefreshRate() const
	{
		return std::lround(fps - 0.49); // 23.976 will become 23, 24 will become 24 etc;
	}
};

enum codec
{
	PCM,
	AC3,
	DTS,
	DTSHD,
	EAC3,
	TRUEHD,
	BITSTREAM,
	PAUSE_OR_NULL
};

static const std::string codecNames[8] = {
	"PCM",
	"AC3",
	"DTS",
	"DTSHD",
	"EAC3",
	"TrueHD",
	"Unidentified",
	"PAUSE_OR_NULL"
};

// the most a TrueHD/MAT data burst can hold: the 61440 byte repetition period less the 8 byte preamble
constexpr uint16_t maxTrueHdDataBurstSize = 61440 - 8;

// The buffer a compressed audio codec needs downstream. MAT bursts vary in length from one burst to the next so a
// TrueHD buffer is sized once for the largest burst, any other codec needs a buffer the size of its data burst.
inline uint16_t compressedAudioBufferSize(codec c, uint16_t dataBurstSize)
{
	return c == TRUEHD ? maxTrueHdDataBurstSize : dataBurstSize;
}

struct audio_format
{
	boolean pcm{true};
	DWORD fs{48000};
	double sampleInterval{static_cast<double>(dshowTicksPerSecond) / 48000};
	BYTE bitDepth{16};
	BYTE bitDepthInBytes{2};
	BYTE channelAllocation{0x00};
	WORD channelValidityMask{0};
	WORD inputChannelCount{2};
	WORD outputChannelCount{2};
	std::array<int, 8> channelOffsets{
		0, 0, not_present, not_present, not_present, not_present, not_present, not_present
	};
	DWORD channelMask{0};
	std::string channelLayout;
	int lfeChannelIndex{not_present};
	double lfeLevelAdjustment{1.0};
	codec codec{PCM};
	// encoded content only
	uint16_t dataBurstSize{0};
	// samples in each buffer of PCM decoded from Dolby MAT, 0 for PCM that comes from the card
	int matSamples{0};
	// why no audio is delivered, the rest of the format is not reported while this is set
	std::string statusNote;
};

inline audio_output_status to_output_status(const audio_format& af)
{
	audio_output_status s;
	if (!af.statusNote.empty())
	{
		s.audioOutNote = af.statusNote;
		return s;
	}
	s.audioOutChannelLayout = af.channelLayout;
	s.audioOutBitDepth = af.bitDepth;
	s.audioOutCodec = codecNames[af.codec];
	s.audioOutFs = af.fs;
	constexpr double epsilon = 1e-6;
	s.audioOutLfeOffset = std::abs(af.lfeLevelAdjustment - unity) <= epsilon * std::abs(af.lfeLevelAdjustment) ? 0 : -10;
	if (af.lfeChannelIndex != not_present)
	{
		s.audioOutLfeChannelIndex = af.lfeChannelIndex + af.channelOffsets[af.lfeChannelIndex];
	}
	s.audioOutChannelCount = af.outputChannelCount;
	s.audioOutDataBurstSize = af.dataBurstSize;
	s.audioOutFromMat = af.matSamples > 0;
	return s;
}

enum frame_writer_strategy :uint8_t
{
	UNKNOWN,
	ANY_RGB,
	YUV2_YV16,
	YUY2_YV16,
	UYVY_YV16,
	V210_P210,
	Y210_P210,
	R210_BGR48,
	BGR10_BGR48,
	STRAIGHT_THROUGH,
	DV_TUNNEL
};

inline const char* to_string(frame_writer_strategy e)
{
	switch (e)
	{
	case ANY_RGB: return "ANY_RGB";
	case YUV2_YV16: return "YUV2_YV16";
	case YUY2_YV16: return "YUY2_YV16";
	case UYVY_YV16: return "UYVY_YV16";
	case V210_P210: return "V210_P210";
	case Y210_P210: return "Y210_P210";
	case R210_BGR48: return "R210_BGR48";
	case BGR10_BGR48: return "BGR10_BGR48";
	case STRAIGHT_THROUGH: return "STRAIGHT_THROUGH";
	case DV_TUNNEL: return "DV_TUNNEL";
	default: return "unknown";
	}
}

// TODO support a list of fall back options
typedef std::map<pixel_format, std::pair<pixel_format, frame_writer_strategy>> pixel_format_fallbacks;

struct frame_metrics
{
	int64_t startTs{0};
	int64_t endTs{0};
	double actualFrameRate;
	metric m1;
	std::string name1{"Capture"};
	metric m2;
	std::string name2{"Conversion"};
	metric m3;
	std::string name3{};
	// per frame, the time the pin thread is occupied by the frame once it is available, i.e. what has to fit in
	// one frame interval
	metric busy;
	// the nominal frame interval for the signal in 100ns units, 0 if unknown
	double intervalTicks{0.0};

	void start(int64_t ts)
	{
		startTs = ts;
	}

	void end(int64_t ts)
	{
		endTs = ts;
		actualFrameRate = 10000000.0 / (static_cast<double>(ts - startTs) / (m1.capacity() - 1));
	}

	void refreshRate(double rate)
	{
		// aim for metrics to update approx once every 1500ms
		intervalTicks = rate > 0.0 ? 10000000.0 / rate : 0.0;
		auto newSize = std::lrint(rate * 3 / 2);
		if (std::in_range<uint16_t>(newSize))
		{
			const uint16_t sz = static_cast<uint16_t>(newSize);
			m1.resize(sz);
			m2.resize(sz);
			m3.resize(sz);
			busy.resize(sz);
		}
		else
		{
			const auto sz = std::numeric_limits<uint16_t>::max();
			m1.resize(sz);
			m2.resize(sz);
			m3.resize(sz);
			busy.resize(sz);
		}
	}
};

enum ts_type : uint8_t
{
	WAITING, // user code starts waiting for a frame
	WAIT_COMPLETE, // user code signalled that frame is available
	BUFFER_ALLOCATED, // buffer provided by the allocator
	BUFFERING, // frame starts to arrive in card memory 
	BUFFERED, // frame completely buffered in card memory
	READING, // user code starts to read the frame
	READ, // user code has access to the entire frame in memory
	CONVERTED, // user code has processed frame into output format
	COMPLETE // system time for comparison
};

static int64_t high_res_now()
{
	using std::chrono::high_resolution_clock;
	using std::chrono::microseconds;
	using std::chrono::duration_cast;
	return duration_cast<microseconds>(high_resolution_clock::now().time_since_epoch()).count() * 10;
}

class frame_ts
{
public:
	frame_ts(device_type pType, bool pVideo):
		mDeviceType(pType),
		mVideo(pVideo)
	{
	}

	void initialise(int64_t pInitTime, int64_t pEndTime)
	{
		mReferenceStartTime = pInitTime;
		mReferenceEndTime = pEndTime;
		reset();
	}

	void snap(int64_t val, ts_type type)
	{
		mTs[type] = offset(val);
	}

	void end()
	{
		mTs[COMPLETE] = high_res_now() - mReferenceEndTime;
	}

	int64_t get(ts_type type) const
	{
		return mTs[type];
	}

	void reset()
	{
		mTs.fill(0);
	}

	boolean recordTo(frame_metrics& metrics) const
	{
		/*
		 * Magewell PRO Video: WAITING, WAIT_COMPLETE, BUFFER_ALLOCATED, BUFFERING, BUFFERED, READING, READ, CONVERTED
		 * Magewell PRO Audio: WAITING, WAIT_COMPLETE, BUFFERING, READING, READ, BUFFER_ALLOCATED, CONVERTED
		 * Magewell USB, Magewell ECO Video: WAIT_COMPLETE, BUFFERING, READ, CONVERTED
		 * Magewell ECO Audio: as Magewell PRO Audio
		 * Decklink: WAIT_COMPLETE, BUFFER_ALLOCATED, READ, CONVERTED
		 */
		bool propagate;
		if (mDeviceType == MW_PRO || (mDeviceType == MW_ECO && !mVideo))
		{
			if (mVideo)
			{
				propagate = metrics.m1.sample(mTs[READ] - mTs[BUFFERING]);
				metrics.m2.sample(mTs[CONVERTED] - mTs[READ]);
				metrics.m3.sample(mTs[READ] - mTs[BUFFERED]);
				metrics.name3 = "Host";
				// the CPU work once the frame has landed; the card's copy overlaps the previous frame's work when the
				// capture is pipelined and is limited by the PCIe link instead, which the bandwidth figure shows
				metrics.busy.sample(mTs[CONVERTED] - mTs[READ]);
			}
			else
			{
				propagate = metrics.m1.sample(mTs[BUFFER_ALLOCATED] - mTs[BUFFERING]);
				metrics.m2.sample(mTs[CONVERTED] - mTs[BUFFER_ALLOCATED]);
			}
		}
		else if (mDeviceType == MW_USB_PLUS || mDeviceType == MW_USB_PRO || mDeviceType == MW_ECO)
		{
			propagate = metrics.m1.sample(mTs[READ] - mTs[BUFFERING]);
			metrics.m2.sample(mTs[CONVERTED] - mTs[READ]);
			metrics.busy.sample(mTs[CONVERTED] - mTs[READ]);
		}
		else
		{
			propagate = metrics.m1.sample(mTs[READ] - mTs[WAIT_COMPLETE]);
			metrics.m2.sample(mTs[CONVERTED] - mTs[READ]);
			metrics.m3.sample(mTs[BUFFER_ALLOCATED] - mTs[WAIT_COMPLETE]);
			metrics.name3 = "Handoff";
			metrics.busy.sample(mTs[CONVERTED] - mTs[WAIT_COMPLETE]);
		}
		if (metrics.m1.size() == 1)
		{
			metrics.start(mTs[COMPLETE]);
		}
		else if (propagate)
		{
			metrics.end(mTs[COMPLETE]);
		}
		return propagate;
	}

private:
	device_type mDeviceType;
	bool mVideo;
	int64_t mReferenceStartTime{0}; // time used to offset all measurement timestamps
	int64_t mReferenceEndTime{0}; // time used to offset the end timestamp
	std::array<int64_t, 9> mTs{};

	int64_t offset(int64_t val) const
	{
		return val - mReferenceStartTime;
	}
};

#endif
