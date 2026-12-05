#pragma once

#include <QByteArray>
#include <QString>

namespace audiostretch {

// The Rubber Band R3 manual (docs/rubberband-r3-help.xml) as plain text, headed by the linked library versions.
[[nodiscard]] QString formatReference(const QByteArray& xml);

}