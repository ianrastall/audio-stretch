#include "main_window.hpp"

#include <audiostretch/main_view_model.hpp>

#include <titania/application.hpp>

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QTimer>

int main(int argc, char* argv[])
{
    const titania::AppIdentity identity{
        QStringLiteral("AudioStretch"),
        // Kept from the Jupiter releases, so taskbar pins and the Start entry carry over.
        QStringLiteral("Jupiter.AudioStretch"),
        audiostretch::MainViewModel::applicationVersion(),
        QStringLiteral("GPL-3.0-or-later"),
    };
    titania::prepareProcess(identity);
    QApplication app(argc, argv);
    titania::initialize(app, identity);

    QCommandLineParser arguments;
    arguments.addHelpOption();
    arguments.addVersionOption();
    arguments.addPositionalArgument(QStringLiteral("audio"), QStringLiteral("An audio file to open."));
    QCommandLineOption smokeTest(QStringLiteral("smoke-test"));
    smokeTest.setFlags(QCommandLineOption::HiddenFromHelp);
    arguments.addOption(smokeTest);
    arguments.process(app);

    audiostretch::MainViewModel viewModel;
    if (!arguments.isSet(smokeTest)) {
        // One-time copy of the Jupiter 0.3 preferences when this version starts for the first time.
        const QString jupiter = qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/Jupiter/AudioStretch/settings.json");
        viewModel.importJupiterSettings(QDir::cleanPath(jupiter));
        viewModel.loadSettings();
    }
    audiostretch::ui::MainWindow window(viewModel);
    window.show();
    const QStringList files = arguments.positionalArguments();
    if (!files.isEmpty() && !arguments.isSet(smokeTest)) {
        viewModel.openSource(files.front());
    }
    if (arguments.isSet(smokeTest)) {
        QTimer::singleShot(0, &app, [&] { app.exit(window.smokeTest() ? 0 : 1); });
    }
    return app.exec();
}
