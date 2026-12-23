// host-check <bundle.wclap>: for every plugin: create, activate, 2 s of audio with a note on its own thread while the
// main thread reads parameters and saves the state, then a state round trip. Prints one line per plugin; exit code 0 if all passed.
#include "wclap-bridge.h"

#include <clap/clap.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr double sampleRate = 48000;
constexpr uint32_t blockSize = 256;

const void *hostExtension(const clap_host *, const char *) { return nullptr; }
void hostRequest(const clap_host *) {}
const clap_host host{CLAP_VERSION_INIT, nullptr, "host-check", "", "", "1.0", hostExtension,
	hostRequest, hostRequest, hostRequest};

struct Events {
	std::vector<clap_event_note> notes;
	clap_input_events in{this, [](const clap_input_events *e) { return uint32_t(self(e)->notes.size()); },
		[](const clap_input_events *e, uint32_t i) -> const clap_event_header * { return &self(e)->notes[i].header; }};
	clap_output_events out{nullptr, [](const clap_output_events *, const clap_event_header *) { return true; }};
	static Events *self(const clap_input_events *e) { return static_cast<Events *>(e->ctx); }
};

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

const char *check(const clap_plugin *plugin, double &rms, uint32_t &paramCount, double &load) {
	if (!plugin->init(plugin)) return "init failed";
	auto ext = [&](const char *id) { return plugin->get_extension(plugin, id); };
	auto *params = static_cast<const clap_plugin_params *>(ext(CLAP_EXT_PARAMS));
	auto *state = static_cast<const clap_plugin_state *>(ext(CLAP_EXT_STATE));
	auto *ports = static_cast<const clap_plugin_audio_ports *>(ext(CLAP_EXT_AUDIO_PORTS));
	paramCount = params ? params->count(plugin) : 0;
	Ports inputs(plugin, ports, true), outputs(plugin, ports, false);
	if (!plugin->activate(plugin, sampleRate, 1, blockSize)) return "activate failed";

	std::atomic<bool> done{false};
	bool saveFailed = false;
	const char *error = nullptr;
	double sum = 0;
	size_t samples = 0;
	std::chrono::duration<double> busy{0};
	std::thread audio([&] {
		if (!plugin->start_processing(plugin)) error = "start_processing failed";
		Events events;
		double phase = 0;
		for (int block = 0; !error && block < int(2 * sampleRate / blockSize); ++block) {
			events.notes.clear();
			if (block == 0 || block == 150)
				events.notes.push_back({{sizeof(clap_event_note), 0, CLAP_CORE_EVENT_SPACE_ID,
					uint16_t(block == 0 ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0}, -1, 0, 0, 60, 0.8});
			for (uint32_t i = 0; i < blockSize; ++i, phase += 0.0576)
				for (auto &port : inputs.data)
					for (auto &channel : port) channel[i] = 0.25f * float(std::sin(phase));
			clap_process process{int64_t(block) * blockSize, blockSize, nullptr, inputs.buffers.data(), outputs.buffers.data(),
				uint32_t(inputs.buffers.size()), uint32_t(outputs.buffers.size()), &events.in, &events.out};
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
	load = busy.count() / 2 * 100;
	rms = samples ? std::sqrt(sum / double(samples)) : 0;
	if (samples && rms == 0) return "silent";

	if (state) {
		std::string first, second;
		if (!saveState(plugin, state, first) || first.empty()) return "state save failed";
		if (!loadState(plugin, state, first)) return "state load failed";
		if (!saveState(plugin, state, second)) return "second state save failed";
		if (first != second) return "state changed in a round trip";
	}
	return nullptr;
}

} // namespace

int main(int argc, char **argv) {
	if (argc != 2) return std::fprintf(stderr, "usage: host-check <bundle.wclap>\n"), 2;
	if (!wclap_global_init(0)) return std::puts("FAIL wclap_global_init"), 1;
	void *handle = wclap_open(argv[1]);
	char message[1024] = "couldn't open the bundle";
	if (!handle || wclap_get_error(handle, message, sizeof(message))) return std::printf("FAIL load: %s\n", message), 1;
	auto *factory = static_cast<const clap_plugin_factory *>(wclap_get_factory(handle, CLAP_PLUGIN_FACTORY_ID));
	if (!factory) return std::puts("FAIL no plugin factory"), 1;
	const uint32_t count = factory->get_plugin_count(factory);
	int failed = count == 0;
	for (uint32_t i = 0; i < count; ++i) {
		const std::string id = factory->get_plugin_descriptor(factory, i)->id;
		const clap_plugin *plugin = factory->create_plugin(factory, &host, id.c_str());
		double rms = 0, load = 0;
		uint32_t params = 0;
		const char *error = plugin ? check(plugin, rms, params, load) : "create_plugin failed";
		if (!error && wclap_get_error(handle, message, sizeof(message))) error = message;
		std::printf("%s %s params=%u rms=%.2f dB cpu=%.1f%%%s%s\n", error ? "FAIL" : "ok  ", id.c_str(), params,
			20 * std::log10(std::fmax(rms, 1e-10)), load, error ? ": " : "", error ? error : "");
		std::fflush(stdout);
		failed += error != nullptr;
		if (plugin) plugin->destroy(plugin);
	}
	wclap_close(handle);
	wclap_global_deinit();
	return failed ? 1 : 0;
}
