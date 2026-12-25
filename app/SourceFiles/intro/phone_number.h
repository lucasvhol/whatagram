// SPDX-License-Identifier: GPL-3.0-or-later
//
// The number typed on "Link with phone number": the country code to start
// from and the whole number to pair with.
#pragma once

#include <QtCore/QString>

namespace Intro {

// The country set in Windows ("Country or region"), like "BR". Not the one
// of the formats: many use English ones elsewhere.
[[nodiscard]] QString SystemRegion();

// The calling code (digits) of a region like "BR", empty when unknown.
[[nodiscard]] QString CallingCode(const QString &region);

enum class PhoneProblem {
	None,
	NoNumber,
	NoCountryCode,
};
struct PhoneNumber {
	QString full; // "+" and digits
	PhoneProblem problem = PhoneProblem::None;
};
// `code` and `number` as typed, with any spaces, dashes and brackets. A
// number that starts with "+" brings its own country code.
[[nodiscard]] PhoneNumber ParsePhoneNumber(
	const QString &code,
	const QString &number);

} // namespace Intro
