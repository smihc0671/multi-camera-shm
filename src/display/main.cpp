#include "app_config.h"
#include "main_window.h"

#include <QApplication>
#include <QMessageBox>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);

    /* Config opsiyonel. Parametre vermezsen config/app.ini kullanilir. */
    const char *configPath = argc >= 2 ? argv[1] : nullptr;
    if (argc > 2) {
        QMessageBox::critical(nullptr, "Kullanim", "qt_reader [config/app.ini]");
        return 1;
    }

    AppConfig config;
    std::string error;
    if (!loadAppConfig(configPath, config, error)) {
        QMessageBox::critical(nullptr, "Config Hatasi", QString::fromStdString(error));
        return 1;
    }

    MainWindow window(config);
    window.show();
    return application.exec();
}
