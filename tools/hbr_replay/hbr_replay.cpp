/*
 * hbr_replay: runs mwrawcap recordings through the filter's HBR line code decoder and IEC 61937 parser, the same way
 * the Magewell Pro audio pin does, and reports what the filter would have done.
 *
 * Build, from an "x64 Native Tools Command Prompt for VS", in this folder:
 *   build.cmd
 *
 * Run:
 *   hbr_replay.exe PREFIX [PREFIX ...]
 *
 * PREFIX is an mwrawcap output prefix: PREFIX.raw holds 192 x 8 32-bit samples per frame, PREFIX.csv one row per frame
 * with the device timestamp and iFrame. Without the csv, frames are taken as consecutive, 1 ms apart.
 *
 * The recordings hold film audio: keep them out of the repository.
 */
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "hbr_line_decoder.h"
#include "iec61937_parser.h"

namespace
{
	constexpr size_t frame_samples = hbr_line_decoder::samples_per_frame * hbr_line_decoder::channels;

	struct frame_meta
	{
		int64_t ts;
		uint32_t iFrame;
	};

	std::vector<frame_meta> ReadCsv(const std::string& name, size_t frames)
	{
		std::vector<frame_meta> meta;
		if (FILE* f = fopen(name.c_str(), "r"))
		{
			char line[256];
			fgets(line, sizeof line, f); // header
			while (fgets(line, sizeof line, f))
			{
				unsigned long long idx;
				long long ts, pc;
				unsigned long count, iFrame;
				if (sscanf(line, "%llu,%lld,%lld,%lu,%lu", &idx, &ts, &pc, &count, &iFrame) == 5)
					meta.push_back({ts, static_cast<uint32_t>(iFrame)});
			}
			fclose(f);
		}
		if (meta.size() != frames)
		{
			if (!meta.empty())
				printf("  csv has %zu rows for %zu frames, using consecutive frames\n", meta.size(), frames);
			meta.clear();
			for (size_t i = 0; i < frames; ++i)
				meta.push_back({static_cast<int64_t>(i) * 10000, static_cast<uint32_t>(i % 32)});
		}
		return meta;
	}

	const char* ActionName(hbr_line_decoder::action a)
	{
		switch (a)
		{
		case hbr_line_decoder::action::hold: return "hold";
		case hbr_line_decoder::action::pcm: return "pcm";
		case hbr_line_decoder::action::bitstream: return "bitstream";
		case hbr_line_decoder::action::silent: return "silent";
		}
		return "?";
	}

	int Replay(const std::string& prefix)
	{
		printf("%s\n", prefix.c_str());
		std::vector<uint32_t> samples;
		if (FILE* f = fopen((prefix + ".raw").c_str(), "rb"))
		{
			_fseeki64(f, 0, SEEK_END);
			const auto bytes = _ftelli64(f);
			_fseeki64(f, 0, SEEK_SET);
			samples.resize(static_cast<size_t>(bytes) / 4);
			samples.resize(fread(samples.data(), 4, samples.size(), f));
			fclose(f);
		}
		else
		{
			printf("  cannot open %s.raw\n", prefix.c_str());
			return 1;
		}
		const size_t frames = samples.size() / frame_samples;
		if (samples.size() % frame_samples)
			printf("  %zu trailing samples ignored\n", samples.size() % frame_samples);
		const auto meta = ReadCsv(prefix + ".csv", frames);

		hbr_line_decoder decoder;
		iec61937_parser parser(hbr_line_decoder::output_bytes);
		std::map<hbr_line_decoder::action, size_t> actions;
		std::map<uint16_t, size_t> payloadSizes;
		size_t lost = 0, missed = 0, resets = 0, bursts = 0, oversize = 0, pauses = 0, unknown = 0;
		int64_t firstBurstFrame = -1;
		int printedChanges = 0;
		std::vector<uint8_t> firstPayload;

		for (size_t i = 0; i < frames; ++i)
		{
			const auto r = decoder.Process(samples.data() + i * frame_samples, meta[i].iFrame, meta[i].ts);
			actions[r.act]++;
			if (r.lostFrame) lost++;
			if (r.missedHeader) missed++;
			if (r.resetParser)
			{
				resets++;
				parser.Reset();
			}
			if (r.stateChanged && printedChanges < 20)
			{
				const auto& s = decoder.State();
				printf("  frame %6zu: %s, locked %d, slot %d, swapped %d, usable %d, line code %d\n", i,
				       ActionName(r.act), s.locked, s.slot, s.swapped, s.usable, s.lineCode);
				if (++printedChanges == 20) printf("  (further state changes not shown)\n");
			}
			if (r.act != hbr_line_decoder::action::bitstream) continue;

			codec c = PCM;
			iec61937_parser::parse_events ev;
			parser.Parse(decoder.Output(), hbr_line_decoder::output_bytes, 192000,
			             hbr_line_decoder::samples_per_frame, c, ev);
			if (ev.droppedOversizeBurst) oversize++;
			if (ev.enteredPause) pauses++;
			if (ev.unknownDataType) unknown++;
			if (ev.completedBurst || parser.PayloadSize() > 0)
			{
				if (parser.PayloadSize() > 0)
				{
					bursts++;
					payloadSizes[parser.PayloadSize()]++;
					if (firstBurstFrame < 0)
					{
						firstBurstFrame = static_cast<int64_t>(i);
						firstPayload.assign(parser.Payload(), parser.Payload() + std::min<size_t>(16, parser.PayloadSize()));
					}
					parser.PayloadSent();
				}
			}
		}

		printf("  %zu frames (%.3f s), %zu lost, %zu missed header frames, %zu parser resets\n", frames,
		       frames / 1000.0, lost, missed, resets);
		printf("  actions:");
		for (const auto& [a, n] : actions) printf(" %s %zu", ActionName(a), n);
		printf("\n");
		const auto& s = decoder.State();
		printf("  final: locked %d, slot %d, swapped %d, usable %d, line code %d\n", s.locked, s.slot, s.swapped,
		       s.usable, s.lineCode);
		printf("  parity errors %llu\n", static_cast<unsigned long long>(decoder.ParityErrors()));
		printf("  bursts %zu, first at frame %lld, oversize dropped %zu, pause %zu, unknown type %zu\n", bursts,
		       static_cast<long long>(firstBurstFrame), oversize, pauses, unknown);
		if (!payloadSizes.empty())
		{
			printf("  payload sizes (%zu distinct):", payloadSizes.size());
			int shown = 0;
			for (const auto& [sz, n] : payloadSizes)
			{
				if (shown++ == 12)
				{
					printf(" ...");
					break;
				}
				printf(" %u x%zu", sz, n);
			}
			printf("\n  first payload:");
			for (auto b : firstPayload) printf(" %02X", b);
			printf("\n");
		}
		printf("\n");
		return 0;
	}
}

int main(int argc, char** argv)
{
	if (argc < 2)
	{
		printf("usage: hbr_replay PREFIX [PREFIX ...]\n");
		return 2;
	}
	int rc = 0;
	for (int i = 1; i < argc; ++i)
	{
		std::string p = argv[i];
		if (p.size() > 4 && (p.ends_with(".raw") || p.ends_with(".csv"))) p.resize(p.size() - 4);
		rc |= Replay(p);
	}
	return rc;
}
