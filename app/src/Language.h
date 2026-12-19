#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>

class QApplication;

/**
 * The interface language.
 *
 * The setting is "system" (the default: follow the language the system was
 * installed in) or one of the twenty codes Maze ships. A system language
 * Maze does not ship falls back to English, so a window is either fully
 * translated or fully English. Translations are loaded once, at start-up,
 * so a new choice applies the next time Maze Connect starts.
 */
class Language : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString setting READ setting WRITE setSetting NOTIFY settingChanged)
    Q_PROPERTY(QString current READ current CONSTANT)
    Q_PROPERTY(QVariantList languages READ languages CONSTANT)
    Q_PROPERTY(QString reportUrl READ reportUrl CONSTANT)

public:
    explicit Language(QObject *parent = nullptr);

    QString setting() const;
    void setSetting(const QString &setting);

    /// The language on screen now.
    QString current() const { return m_current; }

    /// [{code, native, script}] in the website's order, grouped by script.
    static QVariantList languages();

    /// A new GitHub issue titled with the language it is about.
    QString reportUrl() const;

    /// A supported code for any locale spelling ("de_AT.UTF-8", "zh-hk"), or "".
    static QString normalize(const QString &code);

    /// The code to show for a setting: the code itself, or for "system"
    /// (and anything unknown) the system's language, else "en".
    static QString resolve(const QString &setting);

    /// Load the translations for the saved setting and set the layout
    /// direction. Call once, before the QML engine loads.
    void install(QApplication *app);

signals:
    void settingChanged();

private:
    QString m_current = QStringLiteral("en");
};
