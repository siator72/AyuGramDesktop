// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/download_manager/ayu_download_manager.h"

#include "base/base_file_utilities.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "core/file_utilities.h"
#include "data/data_document.h"
#include "data/data_file_origin.h"
#include "data/data_media_types.h"
#include "data/data_peer.h"
#include "data/data_photo.h"
#include "data/data_photo_media.h"
#include "data/data_session.h"
#include "dialogs/dialogs_key.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/box_content.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/rp_widget.h"
#include "ui/vertical_list.h"
#include "ui/widgets/labels.h"
#include "window/window_session_controller.h"
#include "styles/style_dialogs.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtGui/QMouseEvent>
#include <QtGui/QWheelEvent>
#include <QtWidgets/QScrollArea>
#include <QtWidgets/QScrollBar>

#include <algorithm>
#include <map>
#include <memory>
#include <vector>

#include <rpl/event_stream.h>
#include <rpl/lifetime.h>

namespace AyuDownloadManager {
namespace {

constexpr auto kDefaultParallel = 3;

int GlobalParallel = kDefaultParallel;

struct Entry {
	PeerId peerId = 0;
	FullMsgId origin;
	DocumentData *document = nullptr;
	PhotoData *photo = nullptr;
	QString name;
	State state = State::Queued;
	QString path;
	std::shared_ptr<Data::PhotoMedia> view;
};

struct Queue {
	bool paused = false;
	std::vector<Entry> items;
};

QString FolderFor(not_null<Main::Session*> session) {
	const auto custom = Core::App().settings().downloadPath();
	if (!custom.isEmpty()) {
		return custom;
	}
	return File::DefaultDownloadPath(session);
}

class Manager final {
public:
	explicit Manager(not_null<Main::Session*> session);

	void add(FullMsgId id);
	void downloadNow(FullMsgId id);
	[[nodiscard]] Counts counts(PeerId peerId);
	[[nodiscard]] Snapshot snapshot(PeerId peerId);
	void setPaused(PeerId peerId, bool paused);
	void remove(PeerId peerId, int index);
	void move(PeerId peerId, int from, int to);
	void clearFinished(PeerId peerId);
	void clearAll(PeerId peerId, bool deleteFiles);
	void pump();
	void enforceLimit();
	void notify() {
		_updates.fire({});
	}

	[[nodiscard]] rpl::producer<> updates() {
		return _updates.events();
	}

private:
	Queue &queueFor(PeerId peerId) {
		return _queues[peerId];
	}
	void startEntry(Entry &entry);
	void cancelEntry(Entry &entry);
	void checkPending();

	not_null<Main::Session*> _session;
	std::map<PeerId, Queue> _queues;
	rpl::event_stream<> _updates;
	rpl::lifetime _lifetime;
	int _active = 0;
};

Manager::Manager(not_null<Main::Session*> session)
: _session(session) {
	_session->downloaderTaskFinished() | rpl::on_next([=] {
		checkPending();
	}, _lifetime);
}

void Manager::add(FullMsgId id) {
	const auto item = _session->data().message(id);
	if (!item) {
		return;
	}
	const auto media = item->media();
	if (!media) {
		return;
	}
	const auto peerId = item->history()->peer->id;
	auto &queue = queueFor(peerId);
	for (const auto &entry : queue.items) {
		if (entry.origin == id) {
			return;
		}
	}
	Entry entry;
	entry.peerId = peerId;
	entry.origin = id;
	if (const auto doc = media->document()) {
		if (doc->forbidsFileSave()) {
			return;
		}
		entry.document = doc;
		auto name = base::FileNameFromUserString(doc->filename());
		if (name.isEmpty()) {
			name = u"file_"_q + QString::number(id.msg.bare) + u".dat"_q;
		}
		entry.name = name;
	} else if (const auto photo = media->photo()) {
		entry.photo = photo;
		entry.name = u"photo_"_q + QString::number(id.msg.bare) + u".jpg"_q;
	} else {
		return;
	}
	queue.items.push_back(std::move(entry));
	_updates.fire({});
	pump();
}

void Manager::downloadNow(FullMsgId id) {
	add(id);
	const auto item = _session->data().message(id);
	if (!item) {
		return;
	}
	const auto peerId = item->history()->peer->id;
	auto &queue = queueFor(peerId);
	for (auto &entry : queue.items) {
		if (entry.origin != id) {
			continue;
		}
		if (entry.state == State::Failed) {
			entry.state = State::Queued;
		}
		if (entry.state == State::Queued) {
			// PlusMod: an explicit direct download starts right away, even
			// when the queue is paused or the parallel limit is reached.
			startEntry(entry);
			_updates.fire({});
		}
		return;
	}
}

Counts Manager::counts(PeerId peerId) {
	auto result = Counts();
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return result;
	}
	result.paused = it->second.paused;
	for (const auto &entry : it->second.items) {
		switch (entry.state) {
		case State::Queued: ++result.queued; break;
		case State::Downloading: ++result.downloading; break;
		case State::Done: ++result.done; break;
		case State::Failed: ++result.failed; break;
		}
	}
	return result;
}

void Manager::cancelEntry(Entry &entry) {
	if (entry.state != State::Downloading) {
		return;
	}
	// PlusMod: leave the Downloading state before cancelling, so the
	// synchronous downloaderTaskFinished() from cancel() cannot mark a
	// partial file as Done or double-count the active slot.
	entry.state = State::Queued;
	auto shared = false;
	for (auto &single : _queues) {
		for (auto &other : single.second.items) {
			if (&other != &entry
				&& other.state == State::Downloading
				&& ((entry.document && other.document == entry.document)
					|| (entry.photo && other.photo == entry.photo))) {
				shared = true;
			}
		}
	}
	if (!shared && entry.document && entry.document->loading()) {
		entry.document->cancel();
	}
	if (!shared && entry.photo && entry.photo->loading()) {
		entry.photo->cancel();
	}
	entry.view = nullptr;
	--_active;
	if (_active < 0) {
		_active = 0;
	}
}

void Manager::pump() {
	const auto limit = std::max(1, GlobalParallel);
	for (auto &single : _queues) {
		auto &queue = single.second;
		if (queue.paused) {
			continue;
		}
		for (auto &entry : queue.items) {
			if (_active >= limit) {
				return;
			}
			if (entry.state != State::Queued) {
				continue;
			}
			startEntry(entry);
		}
	}
}

void Manager::enforceLimit() {
	// PlusMod: lowering the parallel limit stops the excess downloads.
	for (auto &single : _queues) {
		auto &items = single.second.items;
		for (auto i = int(items.size()) - 1; i >= 0; --i) {
			if (_active <= std::max(1, GlobalParallel)) {
				return;
			}
			cancelEntry(items[i]);
		}
	}
}

void Manager::startEntry(Entry &entry) {
	auto folder = FolderFor(_session);
	if (folder.isEmpty()) {
		entry.state = State::Failed;
		return;
	}
	if (!folder.endsWith('/')) {
		folder += '/';
	}
	QDir().mkpath(folder);
	if (entry.document) {
		entry.path = folder
			+ QString::number(entry.origin.msg.bare)
			+ u'_'
			+ entry.name;
		entry.document->save(entry.origin, entry.path, LoadFromCloudOrLocal, false);
		if (!entry.document->loading()
			&& !entry.document->cancelled()
			&& QFile::exists(entry.path)) {
			entry.state = State::Done;
			return;
		}
		entry.state = State::Downloading;
		++_active;
	} else if (entry.photo) {
		entry.path = folder + entry.name;
		entry.view = entry.photo->createMediaView();
		if (!entry.view) {
			entry.state = State::Failed;
			return;
		}
		entry.view->wanted(Data::PhotoSize::Large, entry.origin);
		if (entry.view->loaded()) {
			entry.state = entry.view->saveToFile(entry.path)
				? State::Done
				: State::Failed;
			entry.view = nullptr;
			return;
		}
		entry.state = State::Downloading;
		++_active;
	}
}

void Manager::checkPending() {
	auto changed = false;
	for (auto &single : _queues) {
		auto &queue = single.second;
		for (auto &entry : queue.items) {
			if (entry.state != State::Downloading) {
				continue;
			}
			if (entry.document) {
				if (!entry.document->loading()) {
					entry.state = (!entry.document->cancelled()
						&& QFile::exists(entry.path))
						? State::Done
						: State::Failed;
					--_active;
					changed = true;
				}
			} else if (entry.view) {
				if (entry.view->loaded()) {
					const auto ok = entry.view->saveToFile(entry.path);
					entry.state = ok ? State::Done : State::Failed;
					entry.view = nullptr;
					--_active;
					changed = true;
				} else if (entry.photo
					&& (entry.photo->cancelled()
						|| entry.photo->failed(Data::PhotoSize::Large))) {
					// PlusMod: don't let a failed/cancelled photo block the queue forever.
					entry.state = State::Failed;
					entry.view = nullptr;
					--_active;
					changed = true;
				}
			}
		}
	}
	if (_active < 0) {
		_active = 0;
	}
	if (changed) {
		_updates.fire({});
		pump();
	}
}

Snapshot Manager::snapshot(PeerId peerId) {
	Snapshot result;
	result.parallel = GlobalParallel;
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return result;
	}
	result.paused = it->second.paused;
	result.items.reserve(it->second.items.size());
	for (const auto &entry : it->second.items) {
		Item item;
		item.peerId = entry.peerId;
		item.origin = entry.origin;
		item.document = entry.document;
		item.photo = entry.photo;
		item.name = entry.name;
		item.state = entry.state;
		result.items.push_back(std::move(item));
	}
	return result;
}

void Manager::setPaused(PeerId peerId, bool paused) {
	auto &queue = queueFor(peerId);
	queue.paused = paused;
	if (paused) {
		// PlusMod: Pause really stops the active downloads of this queue;
		// they go back to Queued and Resume restarts them to the same path.
		for (auto &entry : queue.items) {
			cancelEntry(entry);
		}
	}
	_updates.fire({});
	if (!paused) {
		pump();
	}
}

void Manager::remove(PeerId peerId, int index) {
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return;
	}
	auto &items = it->second.items;
	if (index < 0 || index >= int(items.size())) {
		return;
	}
	cancelEntry(items[index]);
	items.erase(items.begin() + index);
	_updates.fire({});
	pump();
}

void Manager::move(PeerId peerId, int from, int to) {
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return;
	}
	auto &items = it->second.items;
	const auto count = int(items.size());
	if (from < 0 || from >= count || to < 0 || to >= count || from == to) {
		return;
	}
	auto entry = std::move(items[from]);
	items.erase(items.begin() + from);
	items.insert(items.begin() + to, std::move(entry));
	_updates.fire({});
}

void Manager::clearFinished(PeerId peerId) {
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return;
	}
	auto &items = it->second.items;
	items.erase(
		std::remove_if(items.begin(), items.end(), [](const Entry &entry) {
			return entry.state == State::Done;
		}),
		items.end());
	_updates.fire({});
}

void Manager::clearAll(PeerId peerId, bool deleteFiles) {
	const auto it = _queues.find(peerId);
	if (it == _queues.end()) {
		return;
	}
	for (auto &entry : it->second.items) {
		cancelEntry(entry);
		if (deleteFiles && !entry.path.isEmpty()) {
			QFile::remove(entry.path);
		}
	}
	it->second.items.clear();
	if (_active < 0) {
		_active = 0;
	}
	_updates.fire({});
	pump();
}

std::map<Main::Session*, std::unique_ptr<Manager>> &Registry() {
	static auto registry = std::map<Main::Session*, std::unique_ptr<Manager>>();
	return registry;
}

Manager &GetManager(not_null<Main::Session*> session) {
	auto &registry = Registry();
	const auto it = registry.find(session.get());
	if (it != registry.end()) {
		return *it->second;
	}
	auto manager = std::make_unique<Manager>(session);
	const auto raw = manager.get();
	registry.emplace(session.get(), std::move(manager));
	session->lifetime().add([rawSession = session.get()] {
		Registry().erase(rawSession);
	});
	return *raw;
}

constexpr auto kHeaderHeight = 44;
constexpr auto kRowHeight = 56;
constexpr auto kFooterHeight = 48;
constexpr auto kPad = 12;

class Widget final : public Ui::RpWidget {
public:
	Widget(
		QWidget *parent,
		not_null<Window::SessionController*> controller,
		PeerId peerId);

private:
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;

	void reload();
	[[nodiscard]] int heightFor(int count) const;
	[[nodiscard]] QRect pauseRect() const;
	[[nodiscard]] QRect minusRect() const;
	[[nodiscard]] QRect plusRect() const;
	[[nodiscard]] QRect removeRect(int index) const;
	[[nodiscard]] QRect footerRect(int index) const;
	[[nodiscard]] int footerTop() const;

	not_null<Window::SessionController*> _controller;
	not_null<Main::Session*> _session;
	PeerId _peerId = 0;
	Snapshot _snap;
	int _dragIndex = -1;
};

Widget::Widget(
	QWidget *parent,
	not_null<Window::SessionController*> controller,
	PeerId peerId)
: Ui::RpWidget(parent)
, _controller(controller)
, _session(&controller->session())
, _peerId(peerId) {
	_snap = AyuDownloadManager::Get(_session, _peerId);
	AyuDownloadManager::Updates(_session) | rpl::on_next([=] {
		reload();
	}, lifetime());
	resize(480, heightFor(int(_snap.items.size())));
}

int Widget::heightFor(int count) const {
	return kHeaderHeight + std::max(1, count) * kRowHeight + kFooterHeight;
}

void Widget::reload() {
	_snap = AyuDownloadManager::Get(_session, _peerId);
	const auto target = heightFor(int(_snap.items.size()));
	if (target != height()) {
		resize(width(), target);
	}
	update();
}

QRect Widget::pauseRect() const {
	return QRect(kPad, 8, 92, 28);
}

QRect Widget::minusRect() const {
	return QRect(width() - 112, 8, 30, 28);
}

QRect Widget::plusRect() const {
	return QRect(width() - 40, 8, 30, 28);
}

QRect Widget::removeRect(int index) const {
	return QRect(
		width() - kPad - 32,
		kHeaderHeight + index * kRowHeight + (kRowHeight - 32) / 2,
		32,
		32);
}

int Widget::footerTop() const {
	const auto count = std::max(1, int(_snap.items.size()));
	return kHeaderHeight + count * kRowHeight + 10;
}

QRect Widget::footerRect(int index) const {
	const auto avail = width() - 2 * kPad;
	const auto bw = (avail - 12) / 3;
	return QRect(kPad + index * (bw + 6), footerTop(), bw, 28);
}

void Widget::paintEvent(QPaintEvent *e) {
	auto p = Painter(this);
	const auto w = width();
	const auto nameColor = st::dialogsNameFg->c;
	const auto subColor = st::windowSubTextFg->c;
	const auto accent = st::windowActiveTextFg->c;
	const auto bgOver = st::windowBgOver->c;

	const auto paintButton = [&](const QRect &r, const QString &text, bool active) {
		if (r.isEmpty()) {
			return;
		}
		p.setPen(Qt::NoPen);
		p.setBrush(bgOver);
		p.drawRoundedRect(r, 6, 6);
		p.setFont(st::semiboldFont);
		p.setPen(active ? accent : nameColor);
		p.drawText(r, Qt::AlignCenter, text);
	};

	paintButton(
		pauseRect(),
		_snap.paused ? u"Resume"_q : u"Pause"_q,
		_snap.paused);

	{
		paintButton(minusRect(), u"–"_q, false);
		paintButton(plusRect(), u"+"_q, false);
		const auto number = QRect(
			minusRect().right() + 2,
			8,
			plusRect().left() - minusRect().right() - 4,
			28);
		p.setFont(st::semiboldFont);
		p.setPen(nameColor);
		p.drawText(
			number,
			Qt::AlignCenter,
			QString::number(std::max(1, _snap.parallel)));
	}

	p.setFont(st::semiboldFont);
	p.setPen(subColor);
	p.drawText(
		QRect(pauseRect().right() + 8, 8, minusRect().left() - pauseRect().right() - 12, 28),
		Qt::AlignLeft | Qt::AlignVCenter,
		u"Parallel downloads"_q);

	const auto count = int(_snap.items.size());
	for (auto i = 0; i != count; ++i) {
		const auto &item = _snap.items[i];
		const auto y = kHeaderHeight + i * kRowHeight;
		const auto row = QRect(0, y, w, kRowHeight);
		if (i == _dragIndex) {
			p.fillRect(row, bgOver);
		}
		const auto remove = removeRect(i);
		const auto textWidth = std::max(40, remove.left() - kPad - 8);
		const auto name = st::semiboldFont->elided(item.name, textWidth);
		p.setFont(st::semiboldFont);
		p.setPen(nameColor);
		p.drawText(
			QRect(kPad, y + 8, textWidth, 20),
			Qt::AlignLeft | Qt::AlignVCenter,
			name);

		auto status = u"Queued"_q;
		switch (item.state) {
		case State::Queued:
			status = _snap.paused ? u"Paused"_q : u"Queued"_q;
			break;
		case State::Downloading:
			status = u"Downloading…"_q;
			break;
		case State::Done:
			status = u"Done"_q;
			break;
		case State::Failed:
			status = u"Failed"_q;
			break;
		}
		p.setFont(st::normalFont);
		p.setPen(subColor);
		p.drawText(
			QRect(kPad, y + 28, textWidth, 18),
			Qt::AlignLeft | Qt::AlignVCenter,
			status);

		const auto cx = remove.center().x();
		const auto cy = remove.center().y();
		p.setPen(QPen(nameColor, 1.6));
		p.drawLine(cx - 5, cy - 5, cx + 5, cy + 5);
		p.drawLine(cx + 5, cy - 5, cx - 5, cy + 5);

		p.fillRect(QRect(kPad, y + kRowHeight - 1, w - 2 * kPad, 1), bgOver);
	}

	if (!count) {
		p.setFont(st::normalFont);
		p.setPen(subColor);
		p.drawText(
			QRect(kPad, kHeaderHeight, w - 2 * kPad, kRowHeight),
			Qt::AlignCenter,
			u"Nothing queued for this chat.\nRight-click a photo or a file and choose \"Add to download manager\"."_q);
	}

	paintButton(footerRect(0), u"Clear done"_q, false);
	paintButton(footerRect(1), u"Clear list"_q, false);
	paintButton(footerRect(2), u"Delete files"_q, false);
}

void Widget::mousePressEvent(QMouseEvent *e) {
	if (e->button() != Qt::LeftButton) {
		return;
	}
	const auto pos = e->pos();
	if (pauseRect().contains(pos)) {
		SetPaused(_session, _peerId, !_snap.paused);
		return;
	}
	if (minusRect().contains(pos)) {
		SetParallel(_session, _snap.parallel - 1);
		return;
	}
	if (plusRect().contains(pos)) {
		SetParallel(_session, _snap.parallel + 1);
		return;
	}
	if (footerRect(0).contains(pos)) {
		ClearFinished(_session, _peerId);
		return;
	}
	if (footerRect(1).contains(pos)) {
		ClearAll(_session, _peerId, false);
		return;
	}
	if (footerRect(2).contains(pos)) {
		const auto session = _session;
		const auto peerId = _peerId;
		_controller->show(Ui::MakeConfirmBox({
			.text = u"Delete the downloaded files for this chat? "
				"This cannot be undone."_q,
			.confirmed = [=](Fn<void()> &&close) {
				ClearAll(session, peerId, true);
				close();
			},
			.confirmText = u"Delete"_q,
			.confirmStyle = &st::attentionBoxButton,
		}), Ui::LayerOption::CloseOther);
		return;
	}
	const auto count = int(_snap.items.size());
	if (pos.y() >= kHeaderHeight && pos.y() < kHeaderHeight + count * kRowHeight) {
		const auto index = (pos.y() - kHeaderHeight) / kRowHeight;
		if (removeRect(index).contains(pos)) {
			Remove(_session, _peerId, index);
			return;
		}
		_dragIndex = index;
		update();
	}
}

void Widget::mouseMoveEvent(QMouseEvent *e) {
	if (_dragIndex < 0) {
		return;
	}
	if (!(e->buttons() & Qt::LeftButton)) {
		_dragIndex = -1;
		update();
		return;
	}
	const auto count = int(_snap.items.size());
	if (count < 2) {
		return;
	}
	if (e->pos().y() < kHeaderHeight) {
		return;
	}
	auto target = (e->pos().y() - kHeaderHeight) / kRowHeight;
	target = std::clamp(target, 0, count - 1);
	if (target != _dragIndex) {
		const auto from = _dragIndex;
		_dragIndex = target;
		Move(_session, _peerId, from, target);
	}
}

void Widget::mouseReleaseEvent(QMouseEvent *e) {
	if (_dragIndex >= 0) {
		_dragIndex = -1;
		update();
	}
}

void Widget::wheelEvent(QWheelEvent *e) {
	if (_dragIndex < 0) {
		e->ignore();
		return;
	}
	// PlusMod: while dragging a row, the mouse wheel scrolls the box so
	// long queues can be reordered beyond the visible area.
	auto *area = static_cast<QScrollArea*>(nullptr);
	for (auto *parent = parentWidget(); parent; parent = parent->parentWidget()) {
		area = qobject_cast<QScrollArea*>(parent);
		if (area) {
			break;
		}
	}
	if (!area) {
		e->ignore();
		return;
	}
	const auto delta = e->angleDelta().y();
	if (!delta) {
		e->ignore();
		return;
	}
	auto *bar = area->verticalScrollBar();
	bar->setValue(bar->value() - delta / 2);
	e->accept();
	const auto pos = mapFromGlobal(QCursor::pos());
	const auto count = int(_snap.items.size());
	if (count >= 2 && pos.y() >= kHeaderHeight) {
		auto target = (pos.y() - kHeaderHeight) / kRowHeight;
		target = std::clamp(target, 0, count - 1);
		if (target != _dragIndex) {
			const auto from = _dragIndex;
			_dragIndex = target;
			Move(_session, _peerId, from, target);
		}
	}
}

void FillDownloadManagerBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		PeerId peerId) {
	box->setTitle(u"Download manager"_q);
	box->setWidth(480);
	box->verticalLayout()->resizeToWidth(box->width());
	auto widget = object_ptr<Widget>(box->verticalLayout(), controller, peerId);
	box->verticalLayout()->add(std::move(widget));
	box->addButton(rpl::single(u"Close"_q), [=] {
		box->closeBox();
	});
}

} // namespace

void AddMessages(
		not_null<Main::Session*> session,
		const std::vector<FullMsgId> &ids) {
	auto &manager = GetManager(session);
	for (const auto &id : ids) {
		manager.add(id);
	}
}

void DownloadNow(not_null<Main::Session*> session, FullMsgId id) {
	GetManager(session).downloadNow(id);
}

Counts GetCounts(not_null<Main::Session*> session, PeerId peerId) {
	return GetManager(session).counts(peerId);
}

Snapshot Get(not_null<Main::Session*> session, PeerId peerId) {
	return GetManager(session).snapshot(peerId);
}

void SetPaused(
		not_null<Main::Session*> session,
		PeerId peerId,
		bool paused) {
	GetManager(session).setPaused(peerId, paused);
}

void SetParallel(not_null<Main::Session*> session, int count) {
	GlobalParallel = std::clamp(count, 1, 16);
	GetManager(session).enforceLimit();
	for (auto &single : Registry()) {
		if (single.second) {
			single.second->notify();
			single.second->pump();
		}
	}
}

int Parallel() {
	return GlobalParallel;
}

void Remove(not_null<Main::Session*> session, PeerId peerId, int index) {
	GetManager(session).remove(peerId, index);
}

void Move(
		not_null<Main::Session*> session,
		PeerId peerId,
		int from,
		int to) {
	GetManager(session).move(peerId, from, to);
}

void ClearFinished(not_null<Main::Session*> session, PeerId peerId) {
	GetManager(session).clearFinished(peerId);
}

void ClearAll(
		not_null<Main::Session*> session,
		PeerId peerId,
		bool deleteFiles) {
	GetManager(session).clearAll(peerId, deleteFiles);
}

QString Folder(not_null<Main::Session*> session) {
	return FolderFor(session);
}

rpl::producer<> Updates(not_null<Main::Session*> session) {
	return GetManager(session).updates();
}

void ShowBox(
		not_null<Window::SessionController*> controller,
		PeerId peerId) {
	controller->show(Box(FillDownloadManagerBox, controller, peerId));
}

void ShowBox(not_null<Window::SessionController*> controller) {
	auto peerId = PeerId();
	if (const auto peer = controller->activeChatCurrent().peer()) {
		peerId = peer->id;
	}
	ShowBox(controller, peerId);
}

} // namespace AyuDownloadManager
