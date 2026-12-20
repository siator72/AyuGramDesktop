// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "data/data_types.h"

#include <QtCore/QString>

#include <vector>

#include <rpl/producer.h>

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

class DocumentData;
class PhotoData;

namespace AyuDownloadManager {

enum class State {
	Queued,
	Downloading,
	Done,
	Failed,
};

struct Item {
	PeerId peerId = 0;
	FullMsgId origin;
	DocumentData *document = nullptr;
	PhotoData *photo = nullptr;
	QString name;
	State state = State::Queued;
};

struct Snapshot {
	bool paused = false;
	int parallel = 3;
	std::vector<Item> items;
};

void AddMessages(
	not_null<Main::Session*> session,
	const std::vector<FullMsgId> &ids);

[[nodiscard]] Snapshot Get(
	not_null<Main::Session*> session,
	PeerId peerId);

void SetPaused(
	not_null<Main::Session*> session,
	PeerId peerId,
	bool paused);

void SetParallel(not_null<Main::Session*> session, int count);
[[nodiscard]] int Parallel();

void Remove(
	not_null<Main::Session*> session,
	PeerId peerId,
	int index);

void Move(
	not_null<Main::Session*> session,
	PeerId peerId,
	int from,
	int to);

void ClearFinished(not_null<Main::Session*> session, PeerId peerId);
void ClearAll(
	not_null<Main::Session*> session,
	PeerId peerId,
	bool deleteFiles);

[[nodiscard]] QString Folder(not_null<Main::Session*> session);

[[nodiscard]] rpl::producer<> Updates(not_null<Main::Session*> session);

void ShowBox(not_null<Window::SessionController*> controller);
void ShowBox(
	not_null<Window::SessionController*> controller,
	PeerId peerId);

} // namespace AyuDownloadManager
