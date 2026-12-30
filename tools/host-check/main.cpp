// host-check <bundle.wclap>: for every plugin: create, activate, 2 s of audio with a note on its own thread while the
// main thread reads parameters and saves the state, then a state round trip. Prints one line per plugin; exit code 0 if all passed.
// Also fails if the process needed more than 4 GB: one oversized function can take the native compiler over 10 GB
// (only seen on a first load: start with an empty compile cache).
//
// host-check --realtime <bundle.wclap>: for every plugin, 1.5 s each of the main thread formatting parameter texts,
// loading states and doing an editor's usual reads, while a paced audio thread with real-time priority plays notes in
// 128-sample blocks. A block that takes longer than it lasts, or that the bridge skipped, fails.
//
// A note effect (its feature, or a note output without any audio output) has to send notes or MIDI instead of sound, at valid times and in
// order. It gets controllers, pitch bend and pressure, too. A second song
// for it starts with a bar of count-in below beat 0, jumps from beat 4 back to exactly 0 and gets a key twice without a note off between.
// "held" are its notes that still sound 0.5 s after the transport has stopped.
//
// The host's transport plays at 120 bpm, in the first run only from the second second on. CHECK_STATE is the file of a state to load
// before, for a plugin that is silent without one (check_state in wclap/port.toml).
#include "wclap-bridge.h"

#include <clap/clap.h>

#include <sys/resource.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include <time.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace {

constexpr double sampleRate = 48000;
constexpr uint32_t blockSize = 256; // the largest; the real-time run uses 128

const void *hostExtension(const clap_host *, const char *) { return nullptr; }
void hostRequest(const clap_host *) {}
const clap_host host{CLAP_VERSION_INIT, nullptr, "host-check", "", "", "1.0", hostExtension,
	hostRequest, hostRequest, hostRequest};

struct Events {
	std::vector<clap_event_note> notes;
	std::vector<clap_event_midi> midi; // after the notes, all at the block's start
	clap_input_events in{this, [](const clap_input_events *e) { return uint32_t(self(e)->notes.size() + self(e)->midi.size()); },
		[](const clap_input_events *e, uint32_t i) -> const clap_event_header * {
			auto &events = *self(e);
			return i < events.notes.size() ? &events.notes[i].header : &events.midi[i - events.notes.size()].header;
		}};
	clap_output_events out{nullptr, [](const clap_output_events *, const clap_event_header *) { return true; }};
	static Events *self(const clap_input_events *e) { return static_cast<Events *>(e->ctx); }
};

// What a note effect sends
struct NotesOut {
	uint32_t events = 0, notes = 0, lastTime = 0, frames = 0;
	bool held[16][128]{};
	const char *error = nullptr;
	clap_output_events out{this, [](const clap_output_events *o, const clap_event_header *header) {
		static_cast<NotesOut *>(o->ctx)->add(*header);
		return true;
	}};

	void add(const clap_event_header &header) {
		if (header.space_id != CLAP_CORE_EVENT_SPACE_ID) return;
		const bool isMidi = header.type == CLAP_EVENT_MIDI, isNote = header.type == CLAP_EVENT_NOTE_ON || header.type == CLAP_EVENT_NOTE_OFF;
		if (!isMidi && !isNote) return;
		++events;
		if (header.time >= frames) error = "sends an event after the block's end";
		if (header.time < lastTime) error = "sends events that aren't in order";
		lastTime = header.time;
		if (isNote) {
			auto &note = reinterpret_cast<const clap_event_note &>(header);
			set(note.channel, note.key, header.type == CLAP_EVENT_NOTE_ON);
		} else {
			auto &data = reinterpret_cast<const clap_event_midi &>(header).data;
			const int kind = data[0] & 0xf0, channel = data[0] & 15;
			if (data[0] < 0x80 || data[1] > 127 || data[2] > 127) error = "sends invalid MIDI";
			else if (kind == 0x90 || kind == 0x80) set(channel, data[1], kind == 0x90 && data[2] > 0);
			else if (kind == 0xb0 && (data[1] == 120 || data[1] == 123)) std::memset(held[channel], 0, sizeof(held[channel]));
		}
	}
	void set(int channel, int key, bool on) {
		if (on && (channel < 0 || channel > 15 || key < 0 || key > 127)) return void(error = "sends a note without a valid channel and key");
		notes += on;
		for (int c = 0; c < 16; ++c) // -1 means all of them, only for a note off
			for (int k = 0; k < 128; ++k)
				if ((channel < 0 || c == channel) && (key < 0 || k == key)) held[c][k] = on;
	}
	int countHeld() const {
		int count = 0;
		for (auto &channel : held) for (bool key : channel) count += key;
		return count;
	}
};

bool isNoteEffect(const clap_plugin *plugin) {
	for (const char *const *feature = plugin->desc->features; feature && *feature; ++feature)
		if (!std::strcmp(*feature, CLAP_PLUGIN_FEATURE_NOTE_EFFECT)) return true;
	auto *notes = static_cast<const clap_plugin_note_ports *>(plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS));
	auto *audio = static_cast<const clap_plugin_audio_ports *>(plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS));
	return notes && notes->count(plugin, false) > 0 && !(audio && audio->count(plugin, false) > 0);
}

bool saveState(const clap_plugin *plugin, const clap_plugin_state *state, std::string &data) {
	clap_ostream stream{&data, [](const clap_ostream *s, const void *bytes, uint64_t size) {
		static_cast<std::string *>(s->ctx)->append(static_cast<const char *>(bytes), size);
		return int64_t(size);
	}};
	return state->save(plugin, &stream);
}

struct Reader { const std::string &data; size_t at = 0; };
bool loadState(const clap_plugin *plugin, const clap_plugin_state *state, const std::string &data) {
	Reader reader{data};
	clap_istream stream{&reader, [](const clap_istream *s, void *bytes, uint64_t size) {
		auto &r = *static_cast<Reader *>(s->ctx);
		const size_t n = std::min<size_t>(size, r.data.size() - r.at);
		std::memcpy(bytes, r.data.data() + r.at, n);
		r.at += n;
		return int64_t(n);
	}};
	return state->load(plugin, &stream);
}

// The state that CHECK_STATE names, if it does. Returns what went wrong
const char *loadCheckState(const clap_plugin *plugin, const clap_plugin_state *state) {
	const char *path = std::getenv("CHECK_STATE");
	if (!path || !*path) return nullptr;
	std::ifstream file(path, std::ios::binary);
	const std::string data{std::istreambuf_iterator<char>(file), {}};
	if (data.empty()) return "can't read CHECK_STATE";
	return state && loadState(plugin, state, data) ? nullptr : "the state of check_state doesn't load";
}

// Playing in 4/4 at 120 bpm
clap_event_transport transportAt(double seconds) {
	clap_event_transport t{};
	const double beats = seconds * 2, bar = std::floor(beats / 4);
	t.header = {sizeof(t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
	t.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE
		| CLAP_TRANSPORT_HAS_TIME_SIGNATURE | CLAP_TRANSPORT_IS_PLAYING;
	t.song_pos_beats = clap_beattime(std::llround(beats * CLAP_BEATTIME_FACTOR));
	t.song_pos_seconds = clap_sectime(std::llround(seconds * CLAP_SECTIME_FACTOR));
	t.tempo = 120;
	t.bar_start = clap_beattime(std::llround(bar * 4 * CLAP_BEATTIME_FACTOR));
	t.bar_number = int32_t(bar);
	t.tsig_num = t.tsig_denom = 4;
	return t;
}

// Hosts may send parameters without audio, also before the first block. Each one gets the value that it has already
void flushValues(const clap_plugin *plugin, const clap_plugin_params *params) {
	if (!params) return;
	std::vector<clap_event_param_value> values;
	for (uint32_t i = 0, count = params->count(plugin); i < count; ++i) {
		clap_param_info info{};
		clap_event_param_value event{{sizeof(event), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0}};
		if (!params->get_info(plugin, i, &info) || (info.flags & CLAP_PARAM_IS_READONLY) || !params->get_value(plugin, info.id, &event.value)) continue;
		event.param_id = info.id;
		event.note_id = event.port_index = event.channel = event.key = -1;
		values.push_back(event);
	}
	const clap_input_events in{&values, [](const clap_input_events *e) { return uint32_t(static_cast<decltype(values) *>(e->ctx)->size()); },
		[](const clap_input_events *e, uint32_t i) -> const clap_event_header * { return &(*static_cast<decltype(values) *>(e->ctx))[i].header; }};
	const clap_output_events out{nullptr, [](const clap_output_events *, const clap_event_header *) { return true; }};
	params->flush(plugin, &in, &out);
}

struct Ports {
	std::vector<std::vector<std::vector<float>>> data;
	std::vector<std::vector<float *>> pointers;
	std::vector<clap_audio_buffer> buffers;
	Ports(const clap_plugin *plugin, const clap_plugin_audio_ports *ports, bool input) {
		const uint32_t count = ports ? ports->count(plugin, input) : 0;
		for (uint32_t i = 0; i < count; ++i) {
			clap_audio_port_info info{};
			ports->get(plugin, i, input, &info);
			data.emplace_back(info.channel_count, std::vector<float>(blockSize));
		}
		for (auto &port : data) {
			auto &p = pointers.emplace_back();
			for (auto &channel : port) p.push_back(channel.data());
		}
		for (auto &p : pointers) buffers.push_back({p.data(), nullptr, uint32_t(p.size()), 0, 0});
	}
};

const char *check(const clap_plugin *plugin, double &rms, uint32_t &paramCount, double &load, std::string &sent) {
	if (!plugin->init(plugin)) return "init failed";
	auto ext = [&](const char *id) { return plugin->get_extension(plugin, id); };
	auto *params = static_cast<const clap_plugin_params *>(ext(CLAP_EXT_PARAMS));
	auto *state = static_cast<const clap_plugin_state *>(ext(CLAP_EXT_STATE));
	auto *ports = static_cast<const clap_plugin_audio_ports *>(ext(CLAP_EXT_AUDIO_PORTS));
	paramCount = params ? params->count(plugin) : 0;
	const bool noteEffect = isNoteEffect(plugin);
	const char *noteName = std::getenv("CHECK_NOTE");
	const int16_t checkNote = noteName ? int16_t(std::atoi(noteName)) : 60;
	NotesOut notesOut;
	Ports inputs(plugin, ports, true), outputs(plugin, ports, false);
	if (const char *problem = loadCheckState(plugin, state)) return problem;
	flushValues(plugin, params);
	if (!plugin->activate(plugin, sampleRate, 1, blockSize)) return "activate failed";

	std::atomic<bool> done{false};
	bool saveFailed = false;
	const char *error = nullptr;
	double sum = 0;
	size_t samples = 0;
	std::chrono::duration<double> busy{0};
	std::thread audio([&] {
		flushValues(plugin, params);
		if (!plugin->start_processing(plugin)) error = "start_processing failed";
		Events events;
		double phase = 0;
		constexpr int blocks = int(2 * sampleRate / blockSize), stopped = int(0.5 * sampleRate / blockSize);
		constexpr int song = blocks + stopped, bar = int(2 * sampleRate / blockSize), songEnd = song + 3 * bar; // -4 to 4, then 0 to 4
		static_assert(bar * blockSize == 2 * sampleRate, "the second song has to meet its beats exactly");
		for (int block = 0; !error && block < (noteEffect ? songEnd + stopped : blocks); ++block) {
			events.notes.clear();
			events.midi.clear();
			if (noteEffect && block < blocks && block % 20 == 10) {
				const auto value = uint8_t(block % 128);
				for (const auto &data : {std::array<uint8_t, 3>{0xb0, 1, value}, {0xb0, 74, value}, {0xe0, 0, value}, {0xd0, value, 0}})
					events.midi.push_back({{sizeof(clap_event_midi), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0}, 0, {data[0], data[1], data[2]}});
			}
			const int noteEnd = noteEffect ? 325 : 150; // an arpeggiator needs it while the transport plays
			if (block == 0 || block == noteEnd)
				events.notes.push_back({{sizeof(clap_event_note), 0, CLAP_CORE_EVENT_SPACE_ID,
					uint16_t(block == 0 ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0}, -1, 0, 0, checkNote, 0.8});
			if (noteEffect)
				for (const auto &[at, on] : {std::pair{song + 10, true}, {song + bar + 100, true}, {song + 2 * bar + 200, false}})
					if (block == at)
						events.notes.push_back({{sizeof(clap_event_note), 0, CLAP_CORE_EVENT_SPACE_ID,
							uint16_t(on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0}, -1, 0, 0, checkNote, 0.8});
			for (uint32_t i = 0; i < blockSize; ++i, phase += 0.0576)
				for (auto &port : inputs.data)
					for (auto &channel : port) channel[i] = 0.25f * float(std::sin(phase));
			// The first second without a transport, then exactly from the first beat on: what plays on it has to get it
			double seconds = double(block - int(std::ceil(sampleRate / blockSize))) * blockSize / sampleRate;
			if (block >= song) seconds = double(block - song < 2 * bar ? block - song - bar : block - song - 2 * bar) * blockSize / sampleRate;
			clap_event_transport transport = transportAt(block < song ? std::fmax(0, seconds) : seconds);
			if ((block >= blocks && block < song) || block >= songEnd) transport.flags &= ~uint32_t(CLAP_TRANSPORT_IS_PLAYING);
			notesOut.lastTime = 0;
			notesOut.frames = blockSize;
			clap_process process{int64_t(block) * blockSize, blockSize, block < song && seconds < 0 ? nullptr : &transport, inputs.buffers.data(), outputs.buffers.data(),
				uint32_t(inputs.buffers.size()), uint32_t(outputs.buffers.size()), &events.in, noteEffect ? &notesOut.out : &events.out};
			const auto start = std::chrono::steady_clock::now();
			if (plugin->process(plugin, &process) == CLAP_PROCESS_ERROR) error = "process returned an error";
			busy += std::chrono::steady_clock::now() - start;
			for (auto &port : outputs.data)
				for (auto &channel : port)
					for (float x : channel) {
						if (!std::isfinite(x)) error = "output isn't finite";
						sum += double(x) * x;
						++samples;
					}
		}
		plugin->stop_processing(plugin);
		done = true;
	});
	for (uint32_t i = 0; !done; ++i) {
		double value;
		clap_param_info info{};
		if (paramCount && params->get_info(plugin, i % paramCount, &info)) params->get_value(plugin, info.id, &value);
		std::string saved;
		if (state && i % 50 == 0 && !saveState(plugin, state, saved)) saveFailed = true;
		std::this_thread::sleep_for(std::chrono::microseconds(200));
	}
	audio.join();
	plugin->deactivate(plugin);
	if (error) return error;
	if (saveFailed) return "state save failed while processing";
	load = busy.count() / (noteEffect ? 9 : 2) * 100;
	rms = samples ? std::sqrt(sum / double(samples)) : 0;
	if (noteEffect) {
		sent = " events=" + std::to_string(notesOut.events) + " notes=" + std::to_string(notesOut.notes) + " held=" + std::to_string(notesOut.countHeld());
		if (notesOut.error) return notesOut.error;
		if (!notesOut.events) return "sends no notes or MIDI";
	} else if (samples && rms < 1e-5) return "silent"; // -100 dB, like the web check

	if (state) {
		std::string first, second;
		if (!saveState(plugin, state, first) || first.empty()) return "state save failed";
		if (!loadState(plugin, state, first)) return "state load failed";
		if (!saveState(plugin, state, second)) return "second state save failed";
		if (first != second) return "state changed in a round trip";
	}
	return nullptr;
}

bool makeRealtime(double periodMs) {
#ifdef __APPLE__
	mach_timebase_info_data_t base;
	mach_timebase_info(&base);
	auto ticks = [&](double ms) { return uint32_t(ms * 1e6 * base.denom / base.numer); };
	thread_time_constraint_policy_data_t policy{ticks(periodMs), ticks(periodMs * 0.5), ticks(periodMs * 0.9), 1};
	return thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
		reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT) == KERN_SUCCESS;
#else
	(void)periodMs;
	sched_param priority{};
	priority.sched_priority = 70;
	return pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) == 0;
#endif
}

uint64_t skippedBlocks() {
#ifdef HOST_CHECK_SKIPPED_BLOCKS // only our bridge counts them
	return wclap_audio_skipped_blocks();
#else
	return 0;
#endif
}

struct RealtimeResult {
	int blocks = 0, late = 0;
	uint64_t skipped = 0;
	double worstMs = 0, worstCpuMs = 0; // of the same block: much less CPU time means that it was waiting
	double worstQueuedMs = 0; // of that, ready to run but without a CPU core (Linux only)
	double loadMs = 0; // longest state load
	bool priority = false;
	std::string stuck; // what the audio thread was doing when a block got late (Linux only)
};

// How long the calling thread was ready to run without getting a CPU core
double threadQueuedMs() {
	double cpu = 0, queued = 0;
	if (FILE *file = std::fopen("/proc/thread-self/schedstat", "r")) {
		if (std::fscanf(file, "%lf %lf", &cpu, &queued) != 2) queued = 0;
		std::fclose(file);
	}
	return queued * 1e-6;
}

// State and system call of a thread of this process, such as "S 202 ..." for one that sleeps on a futex on x86-64
std::string threadActivity(long thread) {
	std::string out;
	for (const char *what : {"stat", "wchan", "syscall"}) {
		char text[256] = "";
		if (FILE *file = std::fopen(("/proc/self/task/" + std::to_string(thread) + "/" + what).c_str(), "r")) {
			if (!std::fgets(text, sizeof(text), file)) text[0] = 0;
			std::fclose(file);
		}
		std::string line = text;
		if (what[1] == 't') line = line.rfind(')') == std::string::npos ? "" : line.substr(line.rfind(')') + 2, 1);
		if (!line.empty() && line.back() == '\n') line.pop_back();
		out += (out.empty() ? "" : " ") + line.substr(0, 60);
	}
	return out;
}

double threadCpuMs() {
	timespec time{};
	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time);
	return time.tv_sec * 1e3 + time.tv_nsec * 1e-6;
}

const char *checkRealtime(const clap_plugin *plugin, const char *scenario, RealtimeResult &result) {
	using clock = std::chrono::steady_clock;
	constexpr uint32_t frames = 128;
	constexpr double blockMs = 1000.0 * frames / sampleRate;
	auto ext = [&](const char *id) { return plugin->get_extension(plugin, id); };
	auto *params = static_cast<const clap_plugin_params *>(ext(CLAP_EXT_PARAMS));
	auto *state = static_cast<const clap_plugin_state *>(ext(CLAP_EXT_STATE));
	auto *ports = static_cast<const clap_plugin_audio_ports *>(ext(CLAP_EXT_AUDIO_PORTS));
	std::vector<clap_param_info> infos;
	for (uint32_t i = 0; params && i < params->count(plugin); ++i)
		if (clap_param_info info{}; params->get_info(plugin, i, &info)) infos.push_back(info);
	Ports inputs(plugin, ports, true), outputs(plugin, ports, false);
	if (const char *problem = loadCheckState(plugin, state)) return problem;
	if (!plugin->activate(plugin, sampleRate, 1, blockSize)) return "activate failed";

	std::atomic<bool> running{true};
	const char *error = nullptr, *mainError = nullptr;
	const uint64_t skippedBefore = skippedBlocks();
	std::atomic<int64_t> blockStart{0}; // 0 between blocks
	std::atomic<long> audioThread{0};
	std::thread audio([&] {
#ifdef __linux__
		audioThread = syscall(SYS_gettid);
#endif
		result.priority = makeRealtime(blockMs);
		if (!plugin->start_processing(plugin)) error = "start_processing failed";
		Events events;
		events.notes.reserve(1);
		const int notePeriod = int(0.25 * sampleRate / frames); // a note every 250 ms, held for half of it
		auto next = clock::now();
		for (int64_t block = 0; !error && running; ++block) {
			events.notes.clear();
			const int at = int(block % notePeriod);
			if (at == 0 || at == notePeriod / 2)
				events.notes.push_back({{sizeof(clap_event_note), 0, CLAP_CORE_EVENT_SPACE_ID,
					uint16_t(at == 0 ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0}, -1, 0, 0,
					int16_t(45 + block / notePeriod % 12), 0.8});
			const clap_event_transport transport = transportAt(double(block * frames) / sampleRate);
			clap_process process{block * frames, frames, &transport, inputs.buffers.data(), outputs.buffers.data(),
				uint32_t(inputs.buffers.size()), uint32_t(outputs.buffers.size()), &events.in, &events.out};
			const double cpuStart = threadCpuMs(), queuedStart = threadQueuedMs();
			const auto start = clock::now();
			blockStart = start.time_since_epoch().count();
			if (plugin->process(plugin, &process) == CLAP_PROCESS_ERROR) error = "process returned an error";
			const double ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
			blockStart = 0;
			if (ms > result.worstMs)
				result.worstMs = ms, result.worstCpuMs = threadCpuMs() - cpuStart, result.worstQueuedMs = threadQueuedMs() - queuedStart;
			result.late += ms > blockMs;
			++result.blocks;
			next += std::chrono::duration_cast<clock::duration>(std::chrono::duration<double, std::milli>(blockMs));
			std::this_thread::sleep_until(next);
		}
		plugin->stop_processing(plugin);
	});

#ifdef __linux__
	std::thread watch([&] {
		while (running) {
			const int64_t start = blockStart;
			if (start && std::chrono::duration<double, std::milli>(clock::now().time_since_epoch() - clock::duration(start)).count() > blockMs
				&& result.stuck.size() < 200) {
				const std::string activity = threadActivity(audioThread);
				if (blockStart == start && result.stuck.find(activity) == std::string::npos) result.stuck += (result.stuck.empty() ? "" : " | ") + activity;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	});
#endif

	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	const auto end = clock::now() + std::chrono::milliseconds(1500);
	std::string saved;
	size_t next = 0;
	auto text = [&] {
		char buffer[256];
		const auto &info = infos[next++ % infos.size()];
		params->value_to_text(plugin, info.id, info.default_value, buffer, sizeof(buffer));
	};
	if (!std::strcmp(scenario, "state")) {
		if (state && !saveState(plugin, state, saved)) mainError = "state save failed while processing";
		while (state && !mainError && clock::now() < end) {
			const auto start = clock::now();
			if (!loadState(plugin, state, saved)) mainError = "state load failed while processing";
			result.loadMs = std::fmax(result.loadMs, std::chrono::duration<double, std::milli>(clock::now() - start).count());
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	} else if (!std::strcmp(scenario, "texts")) {
		while (!infos.empty() && clock::now() < end) text();
	} else {
		for (int tick = 0; !infos.empty() && clock::now() < end; ++tick) {
			double value;
			for (int i = 0; i < 4; ++i) params->get_value(plugin, infos[next++ % infos.size()].id, &value);
			for (int i = 0; tick % 20 == 0 && i < 40; ++i) text(); // a parameter list scrolls
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}
	running = false;
	audio.join();
#ifdef __linux__
	watch.join();
#endif
	plugin->deactivate(plugin);
	result.skipped = skippedBlocks() - skippedBefore;
	return error ? error : mainError;
}

// One line for all scenarios. Late blocks get one more try: another program can cause those, but not skipped blocks.
bool realtime(const clap_plugin *plugin, const char *id) {
	if (!plugin || !plugin->init(plugin)) return std::printf("FAIL %s: init failed\n", id), false;
	bool passed = true;
	std::string line;
	for (const char *scenario : {"texts", "state", "reads"}) {
		RealtimeResult result;
		const char *error = nullptr;
		int tries = 0;
		do {
			result = {};
			error = checkRealtime(plugin, scenario, result);
		} while (!error && !result.skipped && result.late && ++tries < 2);
		if (error || result.late || result.skipped) passed = false;
		char part[240];
		std::snprintf(part, sizeof(part), " %s: worst %.2f ms (%.2f on the CPU), %d late, %d skipped of %d%s%s%s;", scenario, result.worstMs, result.worstCpuMs,
			result.late, int(result.skipped), result.blocks, tries == 1 ? " (2nd try)" : "",
			result.priority ? "" : " (no real-time priority)", error ? error : "");
		line += part;
		if (result.late) {
			std::snprintf(part, sizeof(part), " [%.2f ms queued for a CPU, longest state load %.2f ms", result.worstQueuedMs, result.loadMs);
			line += part + (result.stuck.empty() ? "" : ", audio thread: " + result.stuck) + "]";
		}
	}
	std::printf("%s %s%s\n", passed ? "ok  " : "FAIL", id, line.c_str());
	return passed;
}

} // namespace

std::string json(const char *text) {
	std::string out = "\"";
	for (const char *c = text ? text : ""; *c; ++c) {
		if (*c == '"' || *c == '\\') out += '\\', out += *c;
		else if (static_cast<unsigned char>(*c) < 0x20) out += ' ';
		else out += *c;
	}
	return out + '"';
}

// The factory's plugins as JSON, for metadata.json
void list(const clap_plugin_factory *factory) {
	std::string out = "[";
	for (uint32_t i = 0; i < factory->get_plugin_count(factory); ++i) {
		const clap_plugin_descriptor *d = factory->get_plugin_descriptor(factory, i);
		out += (i ? ",\n" : "\n") + ("{\"id\": " + json(d->id)) + ", \"name\": " + json(d->name) + ", \"vendor\": " + json(d->vendor)
			+ ", \"version\": " + json(d->version) + ", \"description\": " + json(d->description) + ", \"features\": [";
		for (const char *const *feature = d->features; feature && *feature; ++feature)
			out += (feature == d->features ? "" : ", ") + json(*feature);
		out += "]}";
	}
	std::puts((out + "\n]").c_str());
}

int main(int argc, char **argv) {
	const bool onlyRealtime = argc == 3 && !std::strcmp(argv[1], "--realtime"), onlyList = argc == 3 && !std::strcmp(argv[1], "--list");
	if (argc != 2 && !onlyRealtime && !onlyList) return std::fprintf(stderr, "usage: host-check [--realtime | --list] <bundle.wclap>\n"), 2;
	if (!wclap_global_init(0)) return std::puts("FAIL wclap_global_init"), 1;
	void *handle = wclap_open(argv[argc - 1]);
	char message[1024] = "couldn't open the bundle";
	if (!handle || wclap_get_error(handle, message, sizeof(message))) return std::printf("FAIL load: %s\n", message), 1;
	auto *factory = static_cast<const clap_plugin_factory *>(wclap_get_factory(handle, CLAP_PLUGIN_FACTORY_ID));
	if (!factory) return std::puts("FAIL no plugin factory"), 1;
	if (onlyList) {
		list(factory);
		wclap_close(handle);
		wclap_global_deinit();
		return 0;
	}
	const uint32_t count = factory->get_plugin_count(factory);
	int failed = count == 0;
	for (uint32_t i = 0; i < count; ++i) {
		const std::string id = factory->get_plugin_descriptor(factory, i)->id;
		const clap_plugin *plugin = factory->create_plugin(factory, &host, id.c_str());
		if (onlyRealtime) {
			failed += !realtime(plugin, id.c_str());
			std::fflush(stdout);
			if (plugin) plugin->destroy(plugin);
			continue;
		}
		double rms = 0, load = 0;
		uint32_t params = 0;
		std::string sent;
		const char *error = plugin ? check(plugin, rms, params, load, sent) : "create_plugin failed";
		if (!error && wclap_get_error(handle, message, sizeof(message))) error = message;
		std::printf("%s %s params=%u rms=%.2f dB%s cpu=%.1f%%%s%s\n", error ? "FAIL" : "ok  ", id.c_str(), params,
			20 * std::log10(std::fmax(rms, 1e-10)), sent.c_str(), load, error ? ": " : "", error ? error : "");
		std::fflush(stdout);
		failed += error != nullptr;
		if (plugin) plugin->destroy(plugin);
	}
	if (!onlyRealtime) {
		rusage usage{};
		getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
		const double gigabytes = double(usage.ru_maxrss) / 1e9;
#else
		const double gigabytes = double(usage.ru_maxrss) / 1e6;
#endif
		std::printf("%s peak memory %.1f GB\n", gigabytes > 4 ? "FAIL" : "ok  ", gigabytes);
		failed += gigabytes > 4;
	}
	wclap_close(handle);
	wclap_global_deinit();
	return failed ? 1 : 0;
}
