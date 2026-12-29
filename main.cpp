#include <QApplication>
#include <QNetworkProxyFactory>
#include <QFileInfo>
#include "view3DArea.h"

int main(int argc, char *argv[])
{
    QApplication a(argc, argv);
    // загрузка рельефа из интернета: учитываем системные настройки прокси
    QNetworkProxyFactory::setUseSystemConfiguration(true);

    a.setApplicationDisplayName(QStringLiteral("3DWorld"));
    view3DArea view;
    auto *area3D = &view;
    QString settingsFile;
    QString elevationDirectory;
    bool offlineTiles = false;
    bool npu = false;
    // аргументы: [файл с траекторией] [--terrain широта,долгота[,размер_км]]
    //           [--terrain-stream широта,долгота] [--record файл.rec] [--play файл.rec]
    for(int i = 1; i < argc; i++)
    {
        QString arg = QString::fromLocal8Bit(argv[i]);
        if(arg == "--terrain" && i + 1 < argc)
        {
            QStringList v = QString::fromLocal8Bit(argv[++i]).split(",");
            if(v.size() >= 2)
                area3D->loadTerrainOnline(v[0].toDouble(), v[1].toDouble(),
                                          v.size() > 2 ? v[2].toDouble() : 60.0);
        }else if(arg == "--record" && i + 1 < argc)
        {
            area3D->startRecording(QString::fromLocal8Bit(argv[++i]));
        }else if(arg == "--play" && i + 1 < argc)
        {
            area3D->startPlayback(QString::fromLocal8Bit(argv[++i]));
        }else if(arg == "--terrain-stream" && i + 1 < argc)
        {
            QStringList v = QString::fromLocal8Bit(argv[++i]).split(",");
            if(v.size() >= 2)
                area3D->startTerrainStreaming(v[0].toDouble(), v[1].toDouble());
        }else if (arg == QStringLiteral("--npu")) {
            npu = true;
        }else if (arg == QStringLiteral("--visualvar-settings")) {
            if (i + 1 >= argc) {
                qCritical("--visualvar-settings requires the VisualVar settings file");
                return 2;
            }
            settingsFile = QFileInfo(QString::fromLocal8Bit(argv[++i])).absoluteFilePath();
        }else if (arg == QStringLiteral("--offline-tiles")) {
            offlineTiles = true;
        }else if (arg == QStringLiteral("--terrain-cache")) {
            if (i + 1 >= argc) {
                qCritical("--terrain-cache requires the Terrarium tiles directory");
                return 2;
            }
            const QFileInfo directory(QString::fromLocal8Bit(argv[++i]));
            if (!directory.isDir() || !directory.isReadable()) {
                qCritical("Cannot read Terrarium tiles directory: %s", qPrintable(directory.filePath()));
                return 2;
            }
            elevationDirectory = directory.absoluteFilePath();
        }else
            area3D->loadTXTFile(arg);
    }

    area3D->setLocalTileSettings(settingsFile, offlineTiles, elevationDirectory);
    if (npu && !area3D->startNpuTelemetry())
        return 1;
    area3D->show();
    return a.exec();
}
