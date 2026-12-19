#include "Language.h"

#include <QApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QTranslator>
#include <QUrl>
#include <QUrlQuery>
#include <QVariantMap>

namespace {

const QString kKey = QStringLiteral("ui/language");
const QString kSystem = QStringLiteral("system");

struct Entry {
    const char *code;
    const char *native;
    const char *script;
};

// The Maze website's languages, in its order.
const Entry kLanguages[] = {
    {"en", "English", "Latin"},
    {"tr", "Türkçe", "Latin"},
    {"az", "Azərbaycanca", "Latin"},
    {"de", "Deutsch", "Latin"},
    {"es", "Español", "Latin"},
    {"fr", "Français", "Latin"},
    {"it", "Italiano", "Latin"},
    {"pt_BR", "Português (Brasil)", "Latin"},
    {"nl", "Nederlands", "Latin"},
    {"pl", "Polski", "Latin"},
    {"id", "Bahasa Indonesia", "Latin"},
    {"vi", "Tiếng Việt", "Latin"},
    {"ru", "Русский", "Cyrillic"},
    {"uk", "Українська", "Cyrillic"},
    {"ar", "العربية", "Arabic"},
    {"fa", "فارسی", "Arabic"},
    {"hi", "हिन्दी", "Devanagari"},
    {"zh_CN", "简体中文", "CJK"},
    {"zh_TW", "繁體中文", "CJK"},
    {"ja", "日本語", "CJK"},
    {"ko", "한국어", "CJK"},
};

} // namespace

Language::Language(QObject *parent) : QObject(parent) {}

QString Language::setting() const {
    const QString saved = QSettings().value(kKey, kSystem).toString();
    const QString code = normalize(saved);
    return code.isEmpty() ? kSystem : code;
}

void Language::setSetting(const QString &setting) {
    const QString code = normalize(setting);
    const QString value = code.isEmpty() ? kSystem : code;
    if (value == this->setting()) {
        return;
    }
    QSettings().setValue(kKey, value);
    emit settingChanged();
}

QVariantList Language::languages() {
    QVariantList list;
    for (const Entry &e : kLanguages) {
        list.append(QVariantMap{
            {QStringLiteral("code"), QString::fromUtf8(e.code)},
            {QStringLiteral("native"), QString::fromUtf8(e.native)},
            {QStringLiteral("script"), QString::fromUtf8(e.script)},
        });
    }
    return list;
}

QString Language::reportUrl() const {
    QUrl url(QStringLiteral("https://github.com/berk-kucuk/Maze-Connect/issues/new"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("title"),
                       QStringLiteral("[%1] Translation: ").arg(m_current));
    url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

QString Language::normalize(const QString &code) {
    QString c = code.trimmed().section(QLatin1Char('.'), 0, 0)
                    .section(QLatin1Char('@'), 0, 0)
                    .replace(QLatin1Char('-'), QLatin1Char('_')).toLower();
    if (c.isEmpty()) {
        return {};
    }
    for (const Entry &e : kLanguages) {
        if (QString::fromUtf8(e.code).toLower() == c) {
            return QString::fromUtf8(e.code);
        }
    }
    if (c == QLatin1String("zh_hk") || c == QLatin1String("zh_mo") || c == QLatin1String("zh_hant")) {
        return QStringLiteral("zh_TW");
    }
    const QString base = c.section(QLatin1Char('_'), 0, 0);
    if (base == QLatin1String("pt")) {
        return QStringLiteral("pt_BR");
    }
    if (base == QLatin1String("zh")) {
        return QStringLiteral("zh_CN");
    }
    for (const Entry &e : kLanguages) {
        if (base == QLatin1String(e.code)) {
            return base;
        }
    }
    return {};
}

QString Language::resolve(const QString &setting) {
    const QString chosen = normalize(setting);
    if (!chosen.isEmpty()) {
        return chosen;
    }
    // uiLanguages() follows LANGUAGE, LC_ALL, LC_MESSAGES and LANG, in order.
    for (const QString &ui : QLocale::system().uiLanguages()) {
        const QString code = normalize(ui);
        if (!code.isEmpty()) {
            return code;
        }
    }
    return QStringLiteral("en");
}

void Language::install(QApplication *app) {
    m_current = resolve(setting());
    app->setLayoutDirection(m_current == QLatin1String("ar") || m_current == QLatin1String("fa")
                                ? Qt::RightToLeft : Qt::LeftToRight);
    if (m_current == QLatin1String("en")) {
        return;
    }

    // Qt's own strings (file dialogs, standard buttons).
    auto *qt = new QTranslator(app);
    if (qt->load(QStringLiteral("qt_") + m_current,
                 QLibraryInfo::path(QLibraryInfo::TranslationsPath))) {
        QApplication::installTranslator(qt);
    } else {
        delete qt;
    }

    // Ours, compiled into the binary by qt_add_translations.
    auto *own = new QTranslator(app);
    if (own->load(QStringLiteral(":/i18n/maze-connect_") + m_current)) {
        QApplication::installTranslator(own);
    } else {
        delete own;
    }
}
