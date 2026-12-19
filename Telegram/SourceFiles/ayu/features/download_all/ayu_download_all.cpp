// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/download_all/ayu_download_all.h"

#include "apiwrap.h"
#include "base/base_file_utilities.h"
#include "base/weak_ptr.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "data/data_types.h"
#include "main/main_session.h"

#include <QtCore/QDir>

#include <map>

#include <rpl/event_stream.h>
#include <rpl/lifetime.h>
#include <rpl/producer.h>

namespace AyuDownloadAll {
namespace {

constexpr auto kPageSize = 50;
constexpr auto kMaxParallel = 3;
constexpr auto kBatchSize = 50;

struct Entry {
	FullMsgId origin;
	PhotoData *photo = nullptr;
	DocumentData *document = nullptr;
};

struct Pending {
	Entry entry;
	std::shared_ptr<Data::PhotoMedia> view;
};

class Manager;

[[nodiscard]] std::map<Main::Session*, std::shared_ptr<Manager>> &Managers() {
	static auto result = std::map<Main::Session*, std::shared_ptr<Manager>>();
	return result;
}

[[nodiscard]] QString DownloadFolder(not_null<Main::Session*> session) {
	const auto settings = Core::App().settings().downloadPath();
	if (!settings.isEmpty()) {
		return settings;
	}
	return File::DefaultDownloadPath(session);
}

class Task final : public base::has_weak_ptr {
public:
	Task(not_null<Main::Session*> session, not_null<PeerData*> peer);

	void start();
	void cancel();

	[[nodiscard]] const Progress &progress() const;
	[[nodiscard]] PeerId peerId() const;

	[[nodiscard]] rpl::producer<> updates();

private:
	void requestPage();
	void pageLoaded(const MTPmessages_Messages &result);
	void startDownloading();
	void pump();
	void startEntry(Entry entry);
	void checkPending();
	void finish();
	void updateTotal();

	const not_null<Main::Session*> _session;
	const not_null<PeerData*> _peer;
	const PeerId _peerId;
	QString _folder;

	Progress _progress;
	std::vector<Entry> _entries;
	std::vector<Pending> _pending;
	int _nextEntry = 0;
	int _batchFinished = 0;
	int _offsetId = 0;
	bool _hasMore = true;
	bool _finished = false;

	rpl::event_stream<> _updates;
	rpl::lifetime _lifetime;
};

class Manager final : public base::has_weak_ptr {
public:
	explicit Manager(not_null<Main::Session*> session);

	[[nodiscard]] not_null<Main::Session*> session() const;
	[[nodiscard]] Task *find(PeerId peerId) const;
	void start(not_null<PeerData*> peer);
	void cancel(PeerId peerId);

	[[nodiscard]] rpl::producer<> updates();

private:
	const not_null<Main::Session*> _session;
	std::map<PeerId, std::unique_ptr<Task>> _tasks;
	rpl::event_stream<> _updates;
	rpl::lifetime _lifetime;
};

Task::Task(not_null<Main::Session*> session, not_null<PeerData*> peer)
: _session(session)
, _peer(peer)
, _peerId(peer->id) {
	_progress.peerId = _peerId;
}

PeerId Task::peerId() const {
	return _peerId;
}

const Progress &Task::progress() const {
	return _progress;
}

rpl::producer<> Task::updates() {
	return _updates.events();
}

void Task::start() {
	_folder = DownloadFolder(_session);
	if (_folder.isEmpty()) {
		++_progress.failed;
		finish();
		return;
	}
	QDir().mkpath(_folder);

	_progress.active = true;
	_progress.enumerating = true;
	_updates.fire({});

	_session->downloaderTaskFinished(
	) | rpl::on_next([weak = base::make_weak(this)] {
		if (const auto strong = weak.get()) {
			strong->checkPending();
		}
	}, _lifetime);

	requestPage();
}

void Task::updateTotal() {
	_progress.total = _progress.done
		+ _progress.failed
		+ (int(_entries.size()) - _batchFinished);
}

void Task::finish() {
	_progress.active = false;
	_progress.enumerating = false;
	_finished = true;
	updateTotal();
	_updates.fire({});
}

void Task::cancel() {
	_lifetime.destroy();
	finish();
}

void Task::requestPage() {
	if (!_progress.active) {
		return;
	}
	const auto weak = base::make_weak(this);
	auto done = [weak](const MTPmessages_Messages &result) {
		if (const auto strong = weak.get()) {
			strong->pageLoaded(result);
		}
	};
	auto fail = [weak](const MTP::Error &) {
		if (const auto strong = weak.get()) {
			strong->finish();
		}
	};
	_session->api().request(MTPmessages_GetHistory(
		_peer->input(),
		MTP_int(_offsetId), // offset_id
		MTP_int(0), // offset_date
		MTP_int(0), // add_offset
		MTP_int(kPageSize), // limit
		MTP_int(0), // max_id
		MTP_int(0), // min_id
		MTP_long(0) // hash
	)).done(done).fail(fail).send();
}

void Task::pageLoaded(const MTPmessages_Messages &result) {
	if (!_progress.active) {
		return;
	}
	auto list = QVector<MTPMessage>();
	result.match([&](const MTPDmessages_messages &data) {
		list = data.vmessages().v;
	}, [&](const MTPDmessages_messagesSlice &data) {
		list = data.vmessages().v;
	}, [&](const MTPDmessages_channelMessages &data) {
		list = data.vmessages().v;
	}, [&](const MTPDmessages_messagesNotModified &data) {
	});

	auto minimalId = int32(0);
	auto added = 0;
	for (const auto &message : list) {
		if (message.type() != mtpc_message) {
			continue;
		}
		const auto &data = message.c_message();
		const auto id = data.vid().v;
		if (!minimalId || id < minimalId) {
			minimalId = id;
		}
		const auto media = data.vmedia();
		if (!media) {
			continue;
		}
		const auto origin = FullMsgId(_peerId, IdFromMessage(message));
		if (media->type() == mtpc_messageMediaPhoto) {
			const auto photo = media->c_messageMediaPhoto().vphoto();
			if (!photo || photo->type() != mtpc_photo) {
				continue;
			}
			_entries.push_back({
				.origin = origin,
				.photo = _session->data().processPhoto(*photo).get(),
			});
			++added;
		} else if (media->type() == mtpc_messageMediaDocument) {
			const auto document = media->c_messageMediaDocument().vdocument();
			if (!document || document->type() == mtpc_documentEmpty) {
				continue;
			}
			const auto parsed = _session->data().processDocument(*document);
			const auto isMedia = parsed->isVideoFile()
				|| parsed->isGifv()
				|| parsed->isImage()
				|| parsed->isVoiceMessage();
			if (!isMedia) {
				continue;
			}
			_entries.push_back({
				.origin = origin,
				.document = parsed.get(),
			});
			++added;
		}
	}

	if (!minimalId
		|| int(list.size()) < kPageSize
		|| minimalId == _offsetId) {
		_hasMore = false;
	} else {
		_offsetId = minimalId;
	}

	updateTotal();
	if (added) {
		_updates.fire({});
	}

	// Gather at most kBatchSize items before starting any downloads, so the
	// download manager list never grows into thousands of pending entries.
	if (_hasMore && int(_entries.size()) < kBatchSize) {
		requestPage();
		return;
	}
	startDownloading();
}

void Task::startDownloading() {
	_progress.enumerating = false;
	_updates.fire({});
	if (_entries.empty()) {
		finish();
		return;
	}
	pump();
}

void Task::pump() {
	if (!_progress.active) {
		return;
	}
	while (int(_pending.size()) < kMaxParallel
		&& _nextEntry < int(_entries.size())) {
		startEntry(_entries[_nextEntry++]);
	}
	if (_pending.empty() && _nextEntry >= int(_entries.size())) {
		if (_hasMore) {
			// Batch finished - fetch the next 50 items.
			_entries.clear();
			_nextEntry = 0;
			_batchFinished = 0;
			_progress.enumerating = true;
			updateTotal();
			_updates.fire({});
			requestPage();
		} else {
			finish();
		}
	}
}

void Task::startEntry(Entry entry) {
	if (!_progress.active) {
		return;
	}
	if (entry.document) {
		const auto document = entry.document;
		if (document->forbidsFileSave()) {
			++_progress.failed;
			++_batchFinished;
			updateTotal();
			_updates.fire({});
			return;
		}
		auto name = base::FileNameFromUserString(document->filename());
		if (name.isEmpty()) {
			name = u"file_"_q + QString::number(entry.origin.msg.bare) + u".dat"_q;
		}
		const auto path = _folder
			+ u"/"_q
			+ QString::number(entry.origin.msg.bare)
			+ u"_"_q
			+ name;
		document->save(entry.origin, path, LoadFromCloudOrLocal, false);
		_pending.push_back({ .entry = entry });
	} else if (entry.photo) {
		if (const auto view = entry.photo->createMediaView()) {
			view->wanted(Data::PhotoSize::Large, entry.origin);
			_pending.push_back({ .entry = entry, .view = view });
		} else {
			++_progress.failed;
			++_batchFinished;
			updateTotal();
			_updates.fire({});
		}
	}
}

void Task::checkPending() {
	if (!_progress.active) {
		return;
	}
	auto changed = false;
	for (auto i = int(_pending.size()); i != 0;) {
		--i;
		auto &pending = _pending[i];
		auto ready = false;
		auto ok = true;
		if (pending.entry.document) {
			ready = !pending.entry.document->loading();
		} else if (pending.view) {
			ready = pending.view->loaded();
			if (ready) {
				const auto path = _folder
					+ u"/photo_"_q
					+ QString::number(pending.entry.origin.msg.bare)
					+ u".jpg"_q;
				ok = pending.view->saveToFile(path);
			}
		} else {
			ready = true;
		}
		if (ready) {
			if (ok) {
				++_progress.done;
			} else {
				++_progress.failed;
			}
			++_batchFinished;
			_pending.erase(_pending.begin() + i);
			changed = true;
		}
	}
	if (changed) {
		updateTotal();
		_updates.fire({});
		pump();
	}
}

Manager::Manager(not_null<Main::Session*> session)
: _session(session) {
}

not_null<Main::Session*> Manager::session() const {
	return _session;
}

Task *Manager::find(PeerId peerId) const {
	const auto it = _tasks.find(peerId);
	return (it == _tasks.end()) ? nullptr : it->second.get();
}

rpl::producer<> Manager::updates() {
	return _updates.events();
}

void Manager::start(not_null<PeerData*> peer) {
	const auto peerId = peer->id;
	if (const auto existing = find(peerId)) {
		if (existing->progress().active) {
			return;
		}
		_tasks.erase(peerId);
	}
	auto task = std::make_unique<Task>(_session, peer);
	const auto raw = task.get();
	_tasks[peerId] = std::move(task);

	task->updates() | rpl::on_next([=] {
		_updates.fire({});
	}, _lifetime);

	raw->start();
}

void Manager::cancel(PeerId peerId) {
	if (const auto task = find(peerId)) {
		task->cancel();
	}
}

[[nodiscard]] std::shared_ptr<Manager> GetManager(Main::Session *session) {
	if (!session) {
		return nullptr;
	}
	const auto it = Managers().find(session);
	if (it != Managers().end()) {
		return it->second;
	}
	auto manager = std::make_shared<Manager>(session);
	Managers().emplace(session, manager);
	session->lifetime().add([raw = session] {
		Managers().erase(raw);
	});
	return manager;
}

[[nodiscard]] Task *GetTask(Main::Session *session, PeerId peerId) {
	const auto manager = GetManager(session);
	return manager ? manager->find(peerId) : nullptr;
}

} // namespace

Progress Get(Main::Session *session, PeerId peerId) {
	if (const auto task = GetTask(session, peerId)) {
		return task->progress();
	}
	return {};
}

bool Active(Main::Session *session, PeerId peerId) {
	if (const auto task = GetTask(session, peerId)) {
		return task->progress().active;
	}
	return false;
}

void Start(not_null<Main::Session*> session, not_null<PeerData*> peer) {
	if (const auto manager = GetManager(session)) {
		manager->start(peer);
	}
}

void Cancel(Main::Session *session, PeerId peerId) {
	if (const auto manager = GetManager(session)) {
		manager->cancel(peerId);
	}
}

rpl::producer<> Updates(Main::Session *session) {
	if (const auto manager = GetManager(session)) {
		return manager->updates();
	}
	static auto fallback = rpl::event_stream<>();
	return fallback.events();
}

} // namespace AyuDownloadAll
