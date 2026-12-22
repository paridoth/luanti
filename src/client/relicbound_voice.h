// Relicbound native in-game Push-to-Talk (OpenAL-Soft capture -> HTTP WAV upload)
// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <string>

class ChatBackend;

/// Called from MyEventReceiver::OnEvent on KEY_F4 press/release (works even in menus/formspecs).
void relicbound_voice_set_ptt(bool down);

/// Called once per frame from Game::updateFrame.
void relicbound_voice_step(float dtime, const std::string &player_name, ChatBackend *chat_backend);

/// Cleanly closes any open OpenAL capture device on exit.
void relicbound_voice_shutdown();
