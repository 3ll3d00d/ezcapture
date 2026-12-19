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
#ifndef IEC61937_PARSER_HEADER
#define IEC61937_PARSER_HEADER

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // domain.h needs the Windows types
#include "domain.h"

// IEC 61937-2 Table 2, only the types that are handled
namespace iec61937_type
{
	constexpr uint8_t null_data = 0x00;
	constexpr uint8_t ac3 = 0x01;
	constexpr uint8_t pause = 0x03;
	constexpr uint8_t dts1 = 0x0B;
	constexpr uint8_t dts2 = 0x0C;
	constexpr uint8_t dts3 = 0x0D;
	constexpr uint8_t dtshd = 0x11;
	constexpr uint8_t eac3 = 0x15;
	constexpr uint8_t truehd = 0x16;
}

/**
 * Finds IEC 61937 data bursts in a stream of big endian 16 bit words and collects their payload.
 *
 * Has no dependency on the pin, DirectShow or the logger so that it can be tested: what the pin needs to log, or to
 * record, is returned in parse_events.
 */
class iec61937_parser
{
public:
	enum class parse_result : uint8_t
	{
		nothing, // no bytes of a burst seen
		ok, // bytes of a burst seen, any burst in progress is complete
		partial_burst, // a burst is in progress and needs more frames
		possible_bitstream, // part of a Pa Pb preamble seen at the end of the buffer
	};

	struct parse_events
	{
		// Pa Pb preamble found
		bool foundPaPb{false};
		uint32_t paPbBytesSinceLast{0};
		// Pc Pd preamble describes a burst of a codec we handle
		bool foundCodec{false};
		codec foundCodecType{PCM};
		uint16_t foundBurstSize{0};
		// PAUSE, NULL or an unknown data type, start skipping
		bool enteredPause{false};
		uint8_t pauseDataType{0};
		uint16_t pauseBurstSize{0};
		bool exitedPause{false};
		bool unknownDataType{false};
		uint8_t unknownDataTypeValue{0};
		// a TrueHD burst longer than fits in the repetition period
		bool droppedOversizeBurst{false};
		uint16_t droppedBurstSize{0};
		// a burst completed in this buffer, see payload()
		bool completedBurst{false};
	};

	explicit iec61937_parser(size_t initialBurstBufferSize = 6144) :
		mDataBurstBuffer(initialBurstBufferSize, 0)
	{
	}

	// identifies codecs that are known/expected to be carried via HDMI in an AV setup, from IEC 61937-2 Table 2
	// returns false for a data type that is not known, it is reported as PAUSE_OR_NULL
	static bool CodecFromDataType(uint8_t dataType, uint16_t* burstSize, codec* c)
	{
		switch (dataType)
		{
		case iec61937_type::ac3:
			*burstSize /= 8; // bits
			*c = AC3;
			return true;
		case iec61937_type::dts1:
		case iec61937_type::dts2:
		case iec61937_type::dts3:
			*burstSize /= 8; // bits
			*c = DTS;
			return true;
		case iec61937_type::dtshd:
			*c = DTSHD;
			return true;
		case iec61937_type::eac3:
			*c = EAC3;
			return true;
		case iec61937_type::truehd:
			*c = TRUEHD;
			return true;
		case iec61937_type::null_data:
		case iec61937_type::pause:
			*c = PAUSE_OR_NULL;
			return true;
		default:
			*c = PAUSE_OR_NULL;
			return false;
		}
	}

	/**
	 * Dolby MAT shares the TrueHD data type, but can hold PCM and object metadata instead of TrueHD, which is what an Apple
	 * TV sends for Atmos. A TrueHD decoder finds nothing in it. Both start 07 9E but what follows varies with PCM, so this
	 * is any MAT without the fixed start code that comes before TrueHD.
	 */
	static bool IsMatPcm(const uint8_t* payload, size_t size)
	{
		constexpr uint8_t trueHd[]{
			0x07, 0x9E, 0x00, 0x03, 0x84, 0x01, 0x01, 0x01, 0x80, 0x00,
			0x56, 0xA5, 0x3B, 0xF4, 0x81, 0x83, 0x49, 0x80, 0x77, 0xE0
		};
		return size >= sizeof(trueHd) && memcmp(payload, trueHd, 2) == 0 && memcmp(payload, trueHd, sizeof(trueHd)) != 0;
	}

	// looks for the sync word that every TrueHD stream repeats, for MAT that neither starts as expected nor holds PCM
	static bool HasTrueHdSync(const uint8_t* payload, size_t size)
	{
		constexpr uint8_t sync[]{0xF8, 0x72, 0x6F, 0xBA};
		return std::search(payload, payload + size, std::begin(sync), std::end(sync)) != payload + size;
	}

	/**
	 * Probes a buffer of big endian IEC 61937 words for data bursts and copies their payload.
	 * @param buf the words.
	 * @param bufSize bytes in buf.
	 * @param fs sample rate of the frame being parsed, used for the refresh rate.
	 * @param samplesPerFrame samples in each frame.
	 * @param c in: the codec detected so far, out: the codec of the last Pc found.
	 * @param ev what happened, for logging.
	 */
	parse_result Parse(const uint8_t* buf, uint16_t bufSize, uint32_t fs, uint32_t samplesPerFrame, codec& c,
	                   parse_events& ev)
	{
		uint16_t bytesRead = 0;
		bool copiedBytes = false;
		bool partialDataBurst = false;
		bool maybeBitstream = false;
		bool inPause = c == PAUSE_OR_NULL;

		while (bytesRead < bufSize)
		{
			uint16_t remainingInBurst = std::max(mDataBurstSize - mDataBurstRead, 0);
			if (remainingInBurst > 0)
			{
				uint16_t remainingInBuffer = bufSize - bytesRead;
				auto toCopy = std::min(remainingInBurst, remainingInBuffer);
				memcpy(mDataBurstBuffer.data() + mDataBurstRead, buf + bytesRead, toCopy);
				bytesRead += toCopy;
				mDataBurstRead += toCopy;
				remainingInBurst -= toCopy;
				mBytesSincePaPb += toCopy;
				copiedBytes = true;

				if (remainingInBurst == 0)
				{
					// keep the finished payload apart, the next burst may start in this buffer before it is sent
					std::swap(mDataBurstBuffer, mPayloadBuffer);
					mPayloadSize = mDataBurstSize;
					ev.completedBurst = true;
				}
			}
			// more to read = will need another frame
			if (remainingInBurst > 0)
			{
				partialDataBurst = true;
				continue;
			}

			// no more to read so reset the databurst state ready for the next frame
			mDataBurstSize = mDataBurstRead = 0;

			// burst complete so search the frame for the PaPb preamble F8 72 4E 1F (248 114 78 31)
			for (; (bytesRead < bufSize) && mPaPbBytesRead != 4; ++bytesRead, ++mBytesSincePaPb)
			{
				if (buf[bytesRead] == 0xf8 && mPaPbBytesRead == 0
					|| buf[bytesRead] == 0x72 && mPaPbBytesRead == 1
					|| buf[bytesRead] == 0x4e && mPaPbBytesRead == 2
					|| buf[bytesRead] == 0x1f && mPaPbBytesRead == 3)
				{
					if (++mPaPbBytesRead == 4)
					{
						mDataBurstSize = mDataBurstRead = 0;
						bytesRead++;
						if (!inPause)
						{
							ev.foundPaPb = true;
							ev.paPbBytesSinceLast = mBytesSincePaPb;
						}
						// e.g. 24576 / 768 = 32 for EAC3 will produce a new output sample every 32nd inbound sample
						// at 192kHz there are 1000 samples per second hence effective sample rate is 1000 / 32 = ~31Hzd
						mCompressedAudioRefreshRate = static_cast<double>(fs / samplesPerFrame) /
							((mBytesSincePaPb - 3) / bufSize);
						mBytesSincePaPb = 4;
						maybeBitstream = false;
						break;
					}
				}
				else
				{
					mPaPbBytesRead = 0;
				}
			}

			if (mPaPbBytesRead == 1 || mPaPbBytesRead == 2 || mPaPbBytesRead == 3)
			{
				maybeBitstream = true;
				continue;
			}

			// grab PcPd preamble words
			uint8_t bytesToCopy = std::min(bufSize - bytesRead, 4 - mPcPdBytesRead);
			if (bytesToCopy > 0)
			{
				memcpy(mPcPdBuffer + mPcPdBytesRead, buf + bytesRead, bytesToCopy);
				mPcPdBytesRead += bytesToCopy;
				bytesRead += bytesToCopy;
				mBytesSincePaPb += bytesToCopy;
				copiedBytes = true;
			}

			if (mPcPdBytesRead != 4)
			{
				continue;
			}

			uint16_t burstSize = static_cast<uint16_t>((static_cast<uint16_t>(mPcPdBuffer[2]) << 8) +
				static_cast<uint16_t>(mPcPdBuffer[3]));
			auto dt = static_cast<uint8_t>(mPcPdBuffer[1] & 0x7f);
			codec burstCodec;
			if (!CodecFromDataType(dt, &burstSize, &burstCodec))
			{
				ev.unknownDataType = true;
				ev.unknownDataTypeValue = dt;
			}

			if (burstCodec == TRUEHD && burstSize > maxTrueHdDataBurstSize)
			{
				// cannot fit in the repetition period so the header is corrupt, search again
				ev.droppedOversizeBurst = true;
				ev.droppedBurstSize = burstSize;
				mPaPbBytesRead = mPcPdBytesRead = 0;
				mDataBurstSize = mDataBurstRead = 0;
				continue;
			}

			c = burstCodec;
			mDataBurstSize = burstSize;

			// ignore PAUSE_OR_NULL, start search again
			if (c == PAUSE_OR_NULL)
			{
				if (!inPause)
				{
					inPause = true;
					ev.enteredPause = true;
					ev.pauseDataType = dt;
					ev.pauseBurstSize = mDataBurstSize;
				}
				mPaPbBytesRead = mPcPdBytesRead = 0;
				mDataBurstSize = mPayloadSize = mDataBurstRead = 0;
				continue;
			}

			if (inPause)
			{
				ev.exitedPause = true;
				inPause = false;
			}

			if (mDataBurstBuffer.size() != mDataBurstSize)
			{
				mDataBurstBuffer.resize(mDataBurstSize);
			}

			mPaPbBytesRead = mPcPdBytesRead = 0;
			ev.foundCodec = true;
			ev.foundCodecType = c;
			ev.foundBurstSize = mDataBurstSize;
		}
		return partialDataBurst
			       ? parse_result::partial_burst
			       : maybeBitstream
			       ? parse_result::possible_bitstream
			       : copiedBytes
			       ? parse_result::ok
			       : parse_result::nothing;
	}

	// forget everything, e.g. when the words fed in are no longer a continuation of the earlier ones
	void Reset()
	{
		mPaPbBytesRead = 0;
		mPcPdBytesRead = 0;
		mDataBurstSize = 0;
		mDataBurstRead = 0;
		mPayloadSize = 0;
		mBytesSincePaPb = 0;
	}

	void ResetBytesSincePaPb() { mBytesSincePaPb = 0; }

	// the payload of the last burst completed, valid until the next call to Parse or Reset
	const uint8_t* Payload() const { return mPayloadBuffer.data(); }
	uint16_t PayloadSize() const { return mPayloadSize; }
	void PayloadSent() { mPayloadSize = 0; }

	// size and progress of the burst being read, 0 when none
	uint16_t BurstSize() const { return mDataBurstSize; }
	uint16_t BurstRead() const { return mDataBurstRead; }
	double RefreshRate() const { return mCompressedAudioRefreshRate; }

private:
	uint8_t mPaPbBytesRead{0};
	uint8_t mPcPdBuffer[4]{};
	uint8_t mPcPdBytesRead{0};
	uint16_t mDataBurstSize{0};
	uint16_t mDataBurstRead{0};
	uint16_t mPayloadSize{0};
	uint32_t mBytesSincePaPb{0};
	double mCompressedAudioRefreshRate{0.0};
	std::vector<uint8_t> mDataBurstBuffer;
	std::vector<uint8_t> mPayloadBuffer;
};

#endif
