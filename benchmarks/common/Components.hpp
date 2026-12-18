#pragma once
#include <QJsonObject>

namespace bench {
QJsonObject processing(unsigned seed, unsigned count);
QJsonObject classification(unsigned seed, unsigned size);
QJsonObject microstructure(unsigned size);
QJsonObject orders(unsigned size);
QJsonObject accounting(unsigned limit);
QJsonObject lookup(bool quick);
QJsonObject archive(unsigned count);
QJsonObject historical(unsigned count);
}
