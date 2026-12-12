// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_types.h"

#include <rpl/producer.h>

namespace Main {
class Session;
} // namespace Main

class PeerData;

namespace AyuDownloadAll {

struct Progress {
	PeerId peerId = 0;
	int total = 0;
	int done = 0;
	int failed = 0;
	bool enumerating = false;
	bool active = false;
};

[[nodiscard]] Progress Get(Main::Session *session, PeerId peerId);
[[nodiscard]] bool Active(Main::Session *session, PeerId peerId);

void Start(not_null<Main::Session*> session, not_null<PeerData*> peer);
void Cancel(Main::Session *session, PeerId peerId);

[[nodiscard]] rpl::producer<> Updates(Main::Session *session);

} // namespace AyuDownloadAll
