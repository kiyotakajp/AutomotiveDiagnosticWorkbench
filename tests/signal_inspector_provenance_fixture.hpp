#pragma once

#include <QByteArray>
#include <QString>
#include <QtTest>

namespace adw::test {

inline void add_provenance_lengths()
{
    QTest::addColumn<int>("length");
    QTest::newRow("short") << 7;
    QTest::newRow("32767") << 32767;
    QTest::newRow("32768") << 32768;
    QTest::newRow("33000") << 33000;
    QTest::newRow("dbc-line-limit") << (65536 - 8 - 5);
}

inline QString provenance_name(int length, QChar middle = QLatin1Char('a'))
{
    return QStringLiteral("M") + QString(length - 5, middle) + QStringLiteral("_End");
}

inline QByteArray provenance_profile(const QByteArray& definition)
{
    return "VERSION \"fixture\"\n\n" + definition + "\n SG_ Value : 0|8@1+ (1,0) [0|255] \"\" N\n";
}

} // namespace adw::test
