// Relicbound native in-game Push-to-Talk (OpenAL-Soft capture -> HTTP WAV upload)
// Hold F4 in-game (even while NPC Dialogue is open) to capture 16kHz PCM WAV and POST to Voice Hub.
// SPDX-License-Identifier: LGPL-2.1-or-later

#include "client/relicbound_voice.h"
#include "chat.h"
#include "config.h"
#include "log.h"
#include "settings.h"
#include "util/string.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

#if USE_SOUND && USE_CURL
#include "client/sound/al_helpers.h"
#include "httpfetch.h"
#endif

namespace {

std::atomic<bool> g_ptt_down{false};

#if USE_SOUND && USE_CURL
constexpr int SAMPLE_RATE = 16000;
constexpr size_t MAX_SAMPLES = SAMPLE_RATE * 15; // 15 seconds max per utterance
constexpr size_t MIN_SAMPLES = SAMPLE_RATE / 5;  // 0.2 seconds minimum

ALCdevice *g_cap_dev = nullptr;
bool g_recording = false;
std::vector<int16_t> g_pcm;

static std::string url_encode_simple(const std::string &s)
{
	static const char hex[] = "0123456789ABCDEF";
	std::string out;
	out.reserve(s.size() * 2);
	for (unsigned char c : s) {
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				(c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
			out.push_back(static_cast<char>(c));
		} else {
			out.push_back('%');
			out.push_back(hex[(c >> 4) & 0xF]);
			out.push_back(hex[c & 0xF]);
		}
	}
	return out;
}

static void append_u16_le(std::string &buf, uint16_t v)
{
	buf.push_back(static_cast<char>(v & 0xFF));
	buf.push_back(static_cast<char>((v >> 8) & 0xFF));
}

static void append_u32_le(std::string &buf, uint32_t v)
{
	buf.push_back(static_cast<char>(v & 0xFF));
	buf.push_back(static_cast<char>((v >> 8) & 0xFF));
	buf.push_back(static_cast<char>((v >> 16) & 0xFF));
	buf.push_back(static_cast<char>((v >> 24) & 0xFF));
}

static std::string encode_wav_16k_mono(const std::vector<int16_t> &pcm)
{
	uint32_t data_bytes = static_cast<uint32_t>(pcm.size() * sizeof(int16_t));
	std::string wav;
	wav.reserve(44 + data_bytes);
	wav.append("RIFF", 4);
	append_u32_le(wav, 36 + data_bytes);
	wav.append("WAVE", 4);
	wav.append("fmt ", 4);
	append_u32_le(wav, 16);             // PCM chunk size
	append_u16_le(wav, 1);              // PCM format
	append_u16_le(wav, 1);              // Mono
	append_u32_le(wav, SAMPLE_RATE);    // 16000 Hz
	append_u32_le(wav, SAMPLE_RATE * 2);// Byte rate
	append_u16_le(wav, 2);              // Block align
	append_u16_le(wav, 16);             // Bits per sample
	wav.append("data", 4);
	append_u32_le(wav, data_bytes);
	const size_t offset = wav.size();
	wav.resize(offset + data_bytes);
	std::memcpy(&wav[offset], pcm.data(), data_bytes);
	return wav;
}

static std::string get_voice_hub_url()
{
	if (g_settings && g_settings->exists("relicbound_voice_url")) {
		std::string u = trim(g_settings->get("relicbound_voice_url"));
		if (!u.empty())
			return u;
	}
	return "http://192.168.86.52:8766";
}

static void send_chat_notice(ChatBackend *chat, const std::wstring &msg)
{
	if (chat)
		chat->addMessage(L"", msg);
}

static void drain_capture_samples()
{
	if (!g_cap_dev)
		return;
	ALCint avail = 0;
	alcGetIntegerv(g_cap_dev, ALC_CAPTURE_SAMPLES, 1, &avail);
	if (avail <= 0)
		return;
	size_t room = (g_pcm.size() < MAX_SAMPLES) ? (MAX_SAMPLES - g_pcm.size()) : 0;
	size_t to_read = static_cast<size_t>(avail);
	if (to_read > room)
		to_read = room;
	if (to_read == 0)
		return;
	size_t old_size = g_pcm.size();
	g_pcm.resize(old_size + to_read);
	alcCaptureSamples(g_cap_dev, &g_pcm[old_size], static_cast<ALCsizei>(to_read));
}
#endif

} // namespace

void relicbound_voice_set_ptt(bool down)
{
	g_ptt_down.store(down, std::memory_order_relaxed);
}

void relicbound_voice_step(float /*dtime*/, const std::string &player_name, ChatBackend *chat_backend)
{
#if USE_SOUND && USE_CURL
	bool want_record = g_ptt_down.load(std::memory_order_relaxed);

	if (want_record && !g_recording) {
		g_pcm.clear();
		g_cap_dev = alcCaptureOpenDevice(nullptr, SAMPLE_RATE, AL_FORMAT_MONO16, SAMPLE_RATE * 2);
		if (!g_cap_dev) {
			warningstream << "[RelicboundVoice] alcCaptureOpenDevice failed" << std::endl;
			send_chat_notice(chat_backend,
				L"[Voice] Could not open microphone (check OS microphone permission).");
			g_ptt_down.store(false, std::memory_order_relaxed);
			return;
		}
		alcCaptureStart(g_cap_dev);
		g_recording = true;
		send_chat_notice(chat_backend, L"[Voice] Listening... (release F4 to send)");
		return;
	}

	if (g_recording) {
		drain_capture_samples();
		if (!want_record || g_pcm.size() >= MAX_SAMPLES) {
			alcCaptureStop(g_cap_dev);
			drain_capture_samples();
			alcCaptureCloseDevice(g_cap_dev);
			g_cap_dev = nullptr;
			g_recording = false;

			if (g_pcm.size() < MIN_SAMPLES) {
				send_chat_notice(chat_backend, L"[Voice] Too short — hold F4 while speaking.");
				g_pcm.clear();
				return;
			}

			std::string wav = encode_wav_16k_mono(g_pcm);
			g_pcm.clear();

			std::string base = get_voice_hub_url();
			while (!base.empty() && base.back() == '/')
				base.pop_back();

			HTTPFetchRequest req;
			req.url = base + "/upload?player=" + url_encode_simple(player_name);
			req.method = HTTP_POST;
			req.raw_data = std::move(wav);
			req.extra_headers.push_back("Content-Type: audio/wav");
			req.timeout = 15000;
			req.connect_timeout = 5000;
			req.caller = HTTPFETCH_DISCARD;
			httpfetch_async(req);

			send_chat_notice(chat_backend, L"[Voice] Sent to NPC!");
		}
	}
#else
	(void)player_name;
	(void)chat_backend;
#endif
}

void relicbound_voice_shutdown()
{
#if USE_SOUND && USE_CURL
	if (g_cap_dev) {
		alcCaptureStop(g_cap_dev);
		alcCaptureCloseDevice(g_cap_dev);
		g_cap_dev = nullptr;
	}
	g_recording = false;
	g_pcm.clear();
#endif
}
