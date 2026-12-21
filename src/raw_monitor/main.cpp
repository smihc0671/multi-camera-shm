#include "raw_monitor_window.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);

    RawMonitorWindow window;
    window.show();

    return application.exec();
}
