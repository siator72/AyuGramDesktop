// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include <QtCore/QString>

class QWidget;

namespace AyuAppLock {

[[nodiscard]] bool Enabled();
[[nodiscard]] bool CheckPassword(const QString &password);
[[nodiscard]] QString HashFor(const QString &salt, const QString &password);
void SetPassword(const QString &password);
void ClearPassword();

// Shows a dialog asking for the current password (if any), the new password
// and its confirmation. Enables the lock on success.
void ShowSetPasswordDialog();

// Asks for the current password and only then turns the lock off.
// Without a password set, turns the lock off directly.
void ShowDisablePasswordDialog();

// Creates a full-window overlay asking for the password before the app can be
// used. Call once right after the main window is constructed.
void Install(QWidget *window);

} // namespace AyuAppLock
