/*
 * mwrawcap: captures audio from a Magewell Pro Capture card with nothing but the Magewell SDK, and writes the frames
 * exactly as the driver returns them. No DirectShow, no filter, no player, no processing while capturing.
 *
 * Build, from an "x64 Native Tools Command Prompt for VS", in this folder:
 *   build.cmd
 *
 * Run (needs the Magewell runtime, which installs LibMWCapture.dll):
 *   mwrawcap.exe [--seconds N] [--out PREFIX] [--channel INDEX] [--spin]
 *
 * --seconds  capture time, default 20, at most 120
 * --out      output prefix, default mwrawcap; writes PREFIX.raw, PREFIX.csv and PREFIX.txt
 * --channel  SDK channel index, default: the first Pro Capture channel
 * --spin     poll the driver in a busy loop instead of waiting for its notifications
 *
 * By default it waits for the driver's frame notification and then reads every queued frame, as notifications can be
 * merged. With --spin it never waits. In both modes a frame is kept only if its timestamp is newer than the last one.
 *
 * PREFIX.raw: each frame's 192 x 8 32-bit samples as the SDK returns them (Left0..3, Right0..3 per sample).
 * PREFIX.csv: one row per frame: index, device timestamp (100 ns), PC time (us), cFrameCount, iFrame, dwSyncCode.
 * PREFIX.txt: the same summary as printed to the console.
 */
#define NOMINMAX
#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "LibMWCapture/MWCapture.h"

namespace
{
	struct frame_meta
	{
		LONGLONG deviceTs;
		LONGLONG pcTs;
		DWORD frameCount;
		DWORD frameIdx;
		DWORD syncCode;
	};

	constexpr size_t samplesBytes = sizeof(DWORD) * MWCAP_AUDIO_SAMPLES_PER_FRAME * MWCAP_AUDIO_MAX_NUM_CHANNELS;

	std::string summary;

	void out(const char* fmt, ...)
	{
		char buf[1024];
		va_list args;
		va_start(args, fmt);
		vsnprintf(buf, sizeof(buf), fmt, args);
		va_end(args);
		fputs(buf, stdout);
		summary += buf;
	}

	void printSignal(HCHANNEL ch, const char* when)
	{
		MWCAP_AUDIO_SIGNAL_STATUS st{};
		if (MWGetAudioSignalStatus(ch, &st) != MW_SUCCEEDED)
		{
			out("%s: MWGetAudioSignalStatus failed\n", when);
			return;
		}
		out("%s: channel mask 0x%02x, LPCM %d, %d bits, %lu Hz, channel status valid %d\n", when,
		    st.wChannelValid, st.bLPCM, st.cBitsPerSample, st.dwSampleRate, st.bChannelStatusValid);
	}
}

int main(int argc, char* argv[])
{
	int seconds = 20;
	std::string prefix = "mwrawcap";
	int channelIdx = -1;
	bool spin = false;
	for (int i = 1; i < argc; i++)
	{
		std::string a = argv[i];
		if (a == "--seconds" && i + 1 < argc) seconds = std::clamp(atoi(argv[++i]), 1, 120);
		else if (a == "--out" && i + 1 < argc) prefix = argv[++i];
		else if (a == "--channel" && i + 1 < argc) channelIdx = atoi(argv[++i]);
		else if (a == "--spin") spin = true;
		else
		{
			fprintf(stderr, "usage: mwrawcap [--seconds N] [--out PREFIX] [--channel INDEX] [--spin]\n");
			return 2;
		}
	}

	if (!MWCaptureInitInstance())
	{
		fprintf(stderr, "MWCaptureInitInstance failed\n");
		return 1;
	}
	MWRefreshDevice();

	const int channels = MWGetChannelCount();
	for (int i = 0; i < channels && channelIdx < 0; i++)
	{
		MWCAP_CHANNEL_INFO info{};
		if (MWGetChannelInfoByIndex(i, &info) == MW_SUCCEEDED && info.wFamilyID == MW_FAMILY_ID_PRO_CAPTURE)
			channelIdx = i;
	}
	if (channelIdx < 0 || channelIdx >= channels)
	{
		fprintf(stderr, "no Pro Capture channel found (%d channels)\n", channels);
		MWCaptureExitInstance();
		return 1;
	}

	MWCAP_CHANNEL_INFO info{};
	MWGetChannelInfoByIndex(channelIdx, &info);
	out("Channel %d: %s, serial %s, board %d channel %d, firmware %s %lu.%lu (0x%08lx), driver %lu.%lu.%lu (0x%08lx)\n",
	    channelIdx, info.szProductName, info.szBoardSerialNo, info.byBoardIndex, info.byChannelIndex,
	    info.szFirmwareName, info.dwFirmwareVersion >> 16, info.dwFirmwareVersion & 0xFFFF, info.dwFirmwareVersion,
	    info.dwDriverVersion >> 24, (info.dwDriverVersion >> 16) & 0xFF, info.dwDriverVersion & 0xFFFF,
	    info.dwDriverVersion);

	WCHAR path[256]{};
	MWGetDevicePath(channelIdx, path);
	HCHANNEL ch = MWOpenChannelByPath(path);
	if (ch == nullptr)
	{
		fprintf(stderr, "MWOpenChannelByPath failed\n");
		MWCaptureExitInstance();
		return 1;
	}
	printSignal(ch, "Before");
	out("Mode: %s, %d s\n", spin ? "busy spin" : "notification, then read until empty", seconds);

	// everything the capture loop touches is allocated up front: a frame is 1 ms at 192 kHz
	const size_t maxFrames = static_cast<size_t>(seconds) * 1000 + 2000;
	std::vector<BYTE> samples(maxFrames * samplesBytes);
	std::vector<frame_meta> meta(maxFrames);
	auto* frame = new MWCAP_AUDIO_CAPTURE_FRAME{};

	HANDLE ev = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

	if (MWStartAudioCapture(ch) != MW_SUCCEEDED)
	{
		fprintf(stderr, "MWStartAudioCapture failed\n");
		return 1;
	}
	HNOTIFY notify = MWRegisterNotify(ch, ev, MWCAP_NOTIFY_AUDIO_FRAME_BUFFERED | MWCAP_NOTIFY_AUDIO_SIGNAL_CHANGE |
	                                  MWCAP_NOTIFY_AUDIO_INPUT_SOURCE_CHANGE);
	if (notify == 0)
	{
		fprintf(stderr, "MWRegisterNotify failed\n");
		return 1;
	}

	LARGE_INTEGER qpf, start, now;
	QueryPerformanceFrequency(&qpf);
	QueryPerformanceCounter(&start);
	const LONGLONG endTicks = start.QuadPart + qpf.QuadPart * seconds;

	size_t n = 0;
	LONGLONG lastTs = LLONG_MIN;
	uint64_t notifications = 0, emptyReads = 0, staleReads = 0, signalChanges = 0, waitTimeouts = 0;
	DWORD maxQueued = 0;

	auto readUntilEmpty = [&]
	{
		while (n < maxFrames)
		{
			if (MWCaptureAudioFrame(ch, frame) != MW_SUCCEEDED)
			{
				emptyReads++;
				return;
			}
			if (frame->llTimestamp <= lastTs)
			{
				staleReads++;
				return;
			}
			QueryPerformanceCounter(&now);
			lastTs = frame->llTimestamp;
			memcpy(&samples[n * samplesBytes], frame->adwSamples, samplesBytes);
			meta[n] = {frame->llTimestamp, (now.QuadPart - start.QuadPart) * 1000000 / qpf.QuadPart,
			           frame->cFrameCount, frame->iFrame, frame->dwSyncCode};
			maxQueued = std::max(maxQueued, frame->cFrameCount);
			n++;
		}
	};

	while (n < maxFrames)
	{
		QueryPerformanceCounter(&now);
		if (now.QuadPart >= endTicks) break;

		if (spin)
		{
			if (WaitForSingleObject(ev, 0) == WAIT_OBJECT_0)
			{
				ULONGLONG bits = 0;
				MWGetNotifyStatus(ch, notify, &bits);
				if (bits & (MWCAP_NOTIFY_AUDIO_SIGNAL_CHANGE | MWCAP_NOTIFY_AUDIO_INPUT_SOURCE_CHANGE)) signalChanges++;
			}
			readUntilEmpty();
			continue;
		}

		if (WaitForSingleObject(ev, 100) != WAIT_OBJECT_0)
		{
			waitTimeouts++;
			continue;
		}
		ULONGLONG bits = 0;
		MWGetNotifyStatus(ch, notify, &bits);
		if (bits & (MWCAP_NOTIFY_AUDIO_SIGNAL_CHANGE | MWCAP_NOTIFY_AUDIO_INPUT_SOURCE_CHANGE)) signalChanges++;
		if (bits & MWCAP_NOTIFY_AUDIO_FRAME_BUFFERED)
		{
			notifications++;
			readUntilEmpty();
		}
	}
	QueryPerformanceCounter(&now);
	const double pcSecs = static_cast<double>(now.QuadPart - start.QuadPart) / qpf.QuadPart;

	MWUnregisterNotify(ch, notify);
	MWStopAudioCapture(ch);
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
	printSignal(ch, "After");

	// summary
	out("Frames: %zu in %.3f s on the PC clock%s\n", n, pcSecs, n == maxFrames ? " (buffer full, stopped early)" : "");
	out("Notifications: %llu, empty reads: %llu, stale reads: %llu, wait timeouts: %llu, signal changes: %llu\n",
	    notifications, emptyReads, staleReads, waitTimeouts, signalChanges);
	out("Most frames queued in the driver (cFrameCount): %lu\n", maxQueued);
	if (n > 1)
	{
		const double devSecs = static_cast<double>(meta[n - 1].deviceTs - meta[0].deviceTs) / 1e7;
		const double rate = (n - 1) * static_cast<double>(MWCAP_AUDIO_SAMPLES_PER_FRAME) / devSecs;
		out("Device clock: %.3f s between first and last frame, so %.1f samples/s delivered\n", devSecs, rate);

		std::map<long long, size_t> gaps; // device timestamp gaps in units of 10 us
		std::map<long long, size_t> idxSteps;
		for (size_t i = 1; i < n; i++)
		{
			gaps[(meta[i].deviceTs - meta[i - 1].deviceTs + 50) / 100]++;
			idxSteps[static_cast<long long>(meta[i].frameIdx) - static_cast<long long>(meta[i - 1].frameIdx)]++;
		}
		out("Gaps between frames on the device clock (ms: count):");
		for (const auto& [g, c] : gaps) out(" %.2f: %zu", g / 100.0, c);
		out("\nSteps in iFrame (step: count):");
		for (const auto& [s, c] : idxSteps) out(" %lld: %zu", s, c);
		out("\n");
	}

	// write everything only after capture
	const std::string rawName = prefix + ".raw", csvName = prefix + ".csv", txtName = prefix + ".txt";
	if (FILE* f = fopen(rawName.c_str(), "wb"))
	{
		fwrite(samples.data(), samplesBytes, n, f);
		fclose(f);
	}
	if (FILE* f = fopen(csvName.c_str(), "w"))
	{
		fputs("idx,deviceTs,pcUs,cFrameCount,iFrame,dwSyncCode\n", f);
		for (size_t i = 0; i < n; i++)
			fprintf(f, "%zu,%lld,%lld,%lu,%lu,0x%08lx\n", i, meta[i].deviceTs, meta[i].pcTs, meta[i].frameCount,
			        meta[i].frameIdx, meta[i].syncCode);
		fclose(f);
	}
	if (FILE* f = fopen(txtName.c_str(), "w"))
	{
		fputs(summary.c_str(), f);
		fclose(f);
	}
	printf("Wrote %s, %s, %s\n", rawName.c_str(), csvName.c_str(), txtName.c_str());

	delete frame;
	CloseHandle(ev);
	MWCloseChannel(ch);
	MWCaptureExitInstance();
	return 0;
}
