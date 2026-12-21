// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/app_lock/ayu_app_lock.h"

#include "ayu/ayu_settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QEvent>
#include <QtCore/QPointer>
#include <QtCore/QRandomGenerator>
#include <QtCore/QTimer>
#include <QtGui/QKeyEvent>
#include <QtWidgets/QApplication>
#include <QtWidgets/QDialog>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

namespace AyuAppLock {
namespace {

constexpr auto kMinPasswordLength = 4;
constexpr auto kMaxPasswordLength = 128;

const auto kOverlayStyle = R"(
	QWidget#ayuLockOverlay {
		background-color: #17212b;
	}
	QLabel#ayuLockTitle {
		color: #ffffff;
		font-size: 22px;
		font-weight: 600;
	}
	QLabel#ayuLockSubtitle {
		color: #8a9aa9;
		font-size: 14px;
	}
	QLabel#ayuLockError {
		color: #e06050;
		font-size: 13px;
	}
	QLineEdit {
		background-color: #242f3d;
		border: 1px solid #2f3d4c;
		border-radius: 8px;
		color: #ffffff;
		font-size: 15px;
		padding: 9px 12px;
		selection-background-color: #5288c1;
	}
	QLineEdit:focus {
		border: 1px solid #5288c1;
	}
	QPushButton {
		background-color: #5288c1;
		border: none;
		border-radius: 8px;
		color: #ffffff;
		font-size: 15px;
		font-weight: 600;
		padding: 9px 12px;
	}
	QPushButton:hover {
		background-color: #5d95d1;
	}
	QPushButton:pressed {
		background-color: #4676a8;
	}
)";

[[nodiscard]] QString NewSalt() {
	return QString::number(
		QRandomGenerator::global()->generate64(),
		16).rightJustified(16, '0');
}

[[nodiscard]] bool HasPassword() {
	return !AyuSettings::getInstance().plusModAppLockHash().isEmpty();
}

class LockOverlay final : public QWidget {
public:
	explicit LockOverlay(QWidget *parent);

protected:
	bool eventFilter(QObject *obj, QEvent *e) override;
	void showEvent(QShowEvent *e) override;
	void hideEvent(QHideEvent *e) override;

private:
	void tryUnlock();

	QPointer<QWidget> _window;
	QLineEdit *_password = nullptr;
	QLabel *_error = nullptr;
	QTimer _raiseTimer;

};

LockOverlay::LockOverlay(QWidget *parent)
: QWidget(parent)
, _window(parent) {
	setObjectName(QStringLiteral("ayuLockOverlay"));
	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QLatin1String(kOverlayStyle));
	setFocusPolicy(Qt::StrongFocus);

	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(24, 24, 24, 24);
	layout->setSpacing(12);
	layout->setAlignment(Qt::AlignCenter);

	auto title = new QLabel(
		QStringLiteral("AyuGram is locked"),
		this);
	title->setObjectName(QStringLiteral("ayuLockTitle"));
	title->setAlignment(Qt::AlignCenter);
	layout->addWidget(title);

	auto subtitle = new QLabel(
		QStringLiteral("Enter your password to continue."),
		this);
	subtitle->setObjectName(QStringLiteral("ayuLockSubtitle"));
	subtitle->setAlignment(Qt::AlignCenter);
	layout->addWidget(subtitle);

	layout->addSpacing(12);

	_password = new QLineEdit(this);
	_password->setEchoMode(QLineEdit::Password);
	_password->setPlaceholderText(QStringLiteral("Password"));
	_password->setFixedWidth(280);
	_password->setMaxLength(kMaxPasswordLength);
	layout->addWidget(_password, 0, Qt::AlignCenter);

	_error = new QLabel(this);
	_error->setObjectName(QStringLiteral("ayuLockError"));
	_error->setAlignment(Qt::AlignCenter);
	_error->setFixedHeight(18);
	layout->addWidget(_error);

	auto button = new QPushButton(QStringLiteral("Unlock"), this);
	button->setFixedWidth(280);
	button->setDefault(true);
	button->setCursor(Qt::PointingHandCursor);
	layout->addWidget(button, 0, Qt::AlignCenter);

	connect(button, &QPushButton::clicked, this, [this] {
		tryUnlock();
	});
	connect(_password, &QLineEdit::returnPressed, this, [this] {
		tryUnlock();
	});

	setGeometry(parent->rect());
	qApp->installEventFilter(this);

	_raiseTimer.setInterval(250);
	connect(&_raiseTimer, &QTimer::timeout, this, [this] {
		if (!isVisible()) {
			return;
		}
		if (_window) {
			if (geometry() != _window->rect()) {
				setGeometry(_window->rect());
			}
		}
		raise();
		if (!_password->hasFocus()) {
			_password->setFocus(Qt::OtherFocusReason);
		}
	});
}

void LockOverlay::showEvent(QShowEvent *e) {
	QWidget::showEvent(e);
	raise();
	_password->setFocus(Qt::OtherFocusReason);
	_raiseTimer.start();
}

void LockOverlay::hideEvent(QHideEvent *e) {
	_raiseTimer.stop();
	QWidget::hideEvent(e);
}

bool LockOverlay::eventFilter(QObject *obj, QEvent *e) {
	if (!isVisible()) {
		return QWidget::eventFilter(obj, e);
	}
	const auto widget = qobject_cast<QWidget*>(obj);
	const auto own = !widget
		|| widget == this
		|| isAncestorOf(widget);
	switch (e->type()) {
	case QEvent::ShortcutOverride:
		if (own) {
			e->accept();
			return true;
		}
		break;
	case QEvent::KeyPress:
	case QEvent::KeyRelease:
	case QEvent::MouseButtonPress:
	case QEvent::MouseButtonRelease:
	case QEvent::MouseButtonDblClick:
	case QEvent::Wheel:
		if (!own) {
			return true;
		}
		break;
	default:
		break;
	}
	return QWidget::eventFilter(obj, e);
}

void LockOverlay::tryUnlock() {
	if (!CheckPassword(_password->text())) {
		_error->setText(QStringLiteral("Wrong password, try again."));
		_password->selectAll();
		_password->setFocus(Qt::OtherFocusReason);
		return;
	}
	_password->clear();
	qApp->removeEventFilter(this);
	hide();
	_raiseTimer.stop();
	if (_window) {
		_window->activateWindow();
	}
	deleteLater();
}

class SetPasswordDialog final : public QDialog {
public:
	explicit SetPasswordDialog(QWidget *parent = nullptr);

private:
	void submit();

	const bool _needsCurrent = false;
	QLineEdit *_current = nullptr;
	QLineEdit *_first = nullptr;
	QLineEdit *_second = nullptr;
	QLabel *_error = nullptr;
};

SetPasswordDialog::SetPasswordDialog(QWidget *parent)
: QDialog(parent)
, _needsCurrent(HasPassword()) {
	setWindowTitle(QStringLiteral("Plus Mod"));
	setModal(true);
	setStyleSheet(QLatin1String(kOverlayStyle));
	setAttribute(Qt::WA_StyledBackground, true);
	setMinimumWidth(340);

	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(20, 20, 20, 20);
	layout->setSpacing(10);

	auto title = new QLabel(HasPassword()
		? QStringLiteral("Change lock password")
		: QStringLiteral("Set lock password"), this);
	title->setObjectName(QStringLiteral("ayuLockTitle"));
	layout->addWidget(title);

	if (_needsCurrent) {
		_current = new QLineEdit(this);
		_current->setEchoMode(QLineEdit::Password);
		_current->setPlaceholderText(QStringLiteral("Current password"));
		_current->setMaxLength(kMaxPasswordLength);
		layout->addWidget(_current);
	}
	_first = new QLineEdit(this);
	_first->setEchoMode(QLineEdit::Password);
	_first->setPlaceholderText(QStringLiteral("New password"));
	_first->setMaxLength(kMaxPasswordLength);
	layout->addWidget(_first);

	_second = new QLineEdit(this);
	_second->setEchoMode(QLineEdit::Password);
	_second->setPlaceholderText(QStringLiteral("Repeat new password"));
	_second->setMaxLength(kMaxPasswordLength);
	layout->addWidget(_second);

	_error = new QLabel(this);
	_error->setObjectName(QStringLiteral("ayuLockError"));
	_error->setMinimumHeight(18);
	layout->addWidget(_error);

	auto buttons = new QHBoxLayout();
	auto cancel = new QPushButton(QStringLiteral("Cancel"), this);
	cancel->setStyleSheet(QStringLiteral(
		"QPushButton { background-color: transparent; color: #8a9aa9; }"));
	auto ok = new QPushButton(QStringLiteral("Save"), this);
	buttons->addWidget(cancel);
	buttons->addWidget(ok);
	layout->addLayout(buttons);

	connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
	connect(ok, &QPushButton::clicked, this, [this] { submit(); });
	connect(_second, &QLineEdit::returnPressed, this, [this] { submit(); });

	if (_current) {
		_current->setFocus();
	} else {
		_first->setFocus();
	}
}

void SetPasswordDialog::submit() {
	if (_current && !CheckPassword(_current->text())) {
		_error->setText(QStringLiteral("Wrong current password."));
		_current->selectAll();
		_current->setFocus();
		return;
	}
	const auto first = _first->text();
	if (first.size() > kMaxPasswordLength) {
		_error->setText(QStringLiteral("Password must be at most 128 characters."));
		_first->setFocus();
		return;
	}
	if (first.size() < kMinPasswordLength) {
		_error->setText(QStringLiteral("Password must be at least 4 characters."));
		_first->setFocus();
		return;
	}
	if (first != _second->text()) {
		_error->setText(QStringLiteral("Passwords do not match."));
		_second->selectAll();
		_second->setFocus();
		return;
	}
	SetPassword(first);
	accept();
}

class DisablePasswordDialog final : public QDialog {
public:
	explicit DisablePasswordDialog(QWidget *parent = nullptr);

private:
	void submit();

	QLineEdit *_current = nullptr;
	QLabel *_error = nullptr;
};

DisablePasswordDialog::DisablePasswordDialog(QWidget *parent)
: QDialog(parent) {
	setWindowTitle(QStringLiteral("Plus Mod"));
	setModal(true);
	setStyleSheet(QLatin1String(kOverlayStyle));
	setAttribute(Qt::WA_StyledBackground, true);
	setMinimumWidth(340);

	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(20, 20, 20, 20);
	layout->setSpacing(10);

	auto title = new QLabel(
		QStringLiteral("Turn off app lock"),
		this);
	title->setObjectName(QStringLiteral("ayuLockTitle"));
	layout->addWidget(title);

	auto subtitle = new QLabel(
		QStringLiteral("Enter your current password to turn off the lock."),
		this);
	subtitle->setObjectName(QStringLiteral("ayuLockSubtitle"));
	layout->addWidget(subtitle);

	_current = new QLineEdit(this);
	_current->setEchoMode(QLineEdit::Password);
	_current->setPlaceholderText(QStringLiteral("Current password"));
	_current->setMaxLength(kMaxPasswordLength);
	layout->addWidget(_current);

	_error = new QLabel(this);
	_error->setObjectName(QStringLiteral("ayuLockError"));
	_error->setMinimumHeight(18);
	layout->addWidget(_error);

	auto buttons = new QHBoxLayout();
	auto cancel = new QPushButton(QStringLiteral("Cancel"), this);
	cancel->setStyleSheet(QStringLiteral(
		"QPushButton { background-color: transparent; color: #8a9aa9; }"));
	auto ok = new QPushButton(QStringLiteral("Turn off"), this);
	buttons->addWidget(cancel);
	buttons->addWidget(ok);
	layout->addLayout(buttons);

	connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
	connect(ok, &QPushButton::clicked, this, [this] { submit(); });
	connect(_current, &QLineEdit::returnPressed, this, [this] { submit(); });

	_current->setFocus();
}

void DisablePasswordDialog::submit() {
	if (!CheckPassword(_current->text())) {
		_error->setText(QStringLiteral("Wrong current password."));
		_current->selectAll();
		_current->setFocus();
		return;
	}
	_current->clear();
	AyuSettings::getInstance().setPlusModAppLockEnabled(false);
	accept();
}

} // namespace

bool Enabled() {
	const auto &settings = AyuSettings::getInstance();
	return settings.plusModAppLockEnabled()
		&& !settings.plusModAppLockHash().isEmpty();
}

QString HashFor(const QString &salt, const QString &password) {
	const auto data = (salt + QStringLiteral(":") + password).toUtf8();
	return QString::fromLatin1(
		QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

bool CheckPassword(const QString &password) {
	const auto &settings = AyuSettings::getInstance();
	return !settings.plusModAppLockHash().isEmpty()
		&& HashFor(settings.plusModAppLockSalt(), password)
			== settings.plusModAppLockHash();
}

void SetPassword(const QString &password) {
	const auto salt = NewSalt();
	auto &settings = AyuSettings::getInstance();
	settings.setPlusModAppLockData(HashFor(salt, password), salt);
	settings.setPlusModAppLockEnabled(true);
}

void ClearPassword() {
	auto &settings = AyuSettings::getInstance();
	settings.setPlusModAppLockData(QString(), QString());
	settings.setPlusModAppLockEnabled(false);
}

void ShowSetPasswordDialog() {
	auto dialog = new SetPasswordDialog();
	dialog->setAttribute(Qt::WA_DeleteOnClose, true);
	dialog->exec();
}

void ShowDisablePasswordDialog() {
	if (!HasPassword()) {
		AyuSettings::getInstance().setPlusModAppLockEnabled(false);
		return;
	}
	auto dialog = new DisablePasswordDialog();
	dialog->setAttribute(Qt::WA_DeleteOnClose, true);
	dialog->exec();
}

void Install(QWidget *window) {
	if (!window || !Enabled()) {
		return;
	}
	auto overlay = new LockOverlay(window);
	overlay->show();
}

} // namespace AyuAppLock
