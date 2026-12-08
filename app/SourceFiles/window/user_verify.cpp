// SPDX-License-Identifier: GPL-3.0-or-later
#include "window/user_verify.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDebug>
#include <QtCore/QMetaObject>
#include <QtCore/QPointer>
#include <QtWidgets/QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#include <UserConsentVerifierInterop.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Security.Credentials.UI.h>
#endif // Q_OS_WIN

namespace Window {
namespace {

void Finish(Fn<void(VerifyResult)> done, VerifyResult result) {
	// The WinRT completion runs on a thread-pool thread.
	QMetaObject::invokeMethod(qApp, [done = std::move(done), result] {
		done(result);
	}, Qt::QueuedConnection);
}

} // namespace

void VerifyUser(QWidget *window, const QString &message, Fn<void(VerifyResult)> done) {
#ifdef Q_OS_WIN
	using namespace winrt::Windows::Security::Credentials::UI;
	using winrt::Windows::Foundation::AsyncStatus;
	using winrt::Windows::Foundation::IAsyncOperation;
	try {
		const auto hwnd = window ? reinterpret_cast<HWND>(window->window()->winId()) : nullptr;
		const auto interop = winrt::get_activation_factory<
			UserConsentVerifier,
			IUserConsentVerifierInterop>();
		const auto text = winrt::hstring(reinterpret_cast<const wchar_t*>(message.utf16()));
		auto operation = IAsyncOperation<UserConsentVerificationResult>{ nullptr };
		winrt::check_hresult(interop->RequestVerificationForWindowAsync(
			hwnd,
			reinterpret_cast<HSTRING>(winrt::get_abi(text)),
			winrt::guid_of<IAsyncOperation<UserConsentVerificationResult>>(),
			winrt::put_abi(operation)));
		operation.Completed([done](
				const IAsyncOperation<UserConsentVerificationResult> &op,
				AsyncStatus status) {
			auto result = VerifyResult::Failed;
			if (status == AsyncStatus::Completed) {
				try {
					switch (op.GetResults()) {
					case UserConsentVerificationResult::Verified:
						result = VerifyResult::Verified;
						break;
					case UserConsentVerificationResult::Canceled:
						result = VerifyResult::Canceled;
						break;
					case UserConsentVerificationResult::DeviceNotPresent:
					case UserConsentVerificationResult::NotConfiguredForUser:
					case UserConsentVerificationResult::DisabledByPolicy:
						result = VerifyResult::NotAvailable;
						break;
					default:
						break;
					}
				} catch (const winrt::hresult_error &e) {
					qWarning() << "user verification result failed:" << Qt::hex << uint(e.code());
				}
			} else if (status == AsyncStatus::Canceled) {
				result = VerifyResult::Canceled;
			}
			Finish(done, result);
		});
	} catch (const winrt::hresult_error &e) {
		qWarning() << "user verification unavailable:" << Qt::hex << uint(e.code());
		Finish(std::move(done), VerifyResult::NotAvailable);
	}
#else // Q_OS_WIN
	Finish(std::move(done), VerifyResult::NotAvailable);
#endif // Q_OS_WIN
}

} // namespace Window
